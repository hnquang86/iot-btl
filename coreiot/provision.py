"""Tự tạo toàn bộ cấu hình trên CoreIOT: device profile, thiết bị, RuleChain, dashboard, cảnh báo.

    python coreiot/provision.py --host https://app.coreiot.io --user email-cua-ban

Mật khẩu được hỏi trên màn hình và không lưu lại. Nếu đăng nhập bằng Google, dùng --jwt
(CoreIOT > avatar > Security > Copy JWT token). Chạy lại nhiều lần không tạo trùng.
Chỉ cần thư viện chuẩn của Python 3.9+.
"""
from __future__ import annotations

import argparse
import getpass
import json
import sys
import urllib.error
import urllib.parse
import urllib.request
import uuid
from pathlib import Path

DEVICE = "IOT-ENV-MAIN"
PROFILE = "IOT-ENV"
CHAIN = "IOT-ENV RuleChain"
DASHBOARD = "Giám sát môi trường và quạt thông gió"
ALARM_HEAT = "Chỉ số nóng vượt ngưỡng"
ALARM_OFFLINE = "Thiết bị mất kết nối"
ALARM_AI = "AI phát hiện dữ liệu bất thường"
GATEWAY = "IOT-ENV-GATEWAY"
REMOTE_PROFILE = "IOT-ENV-REMOTE"

SERVER_ATTRIBUTES = {"hi_on": 41, "hi_off": 39, "auto_vent": True}
SHARED_ATTRIBUTES = {"fan_temp_on": 30, "fan_temp_off": 28, "fan_humi_on": 75, "fan_humi_off": 70,
                     "fan_logic": "any", "fan_mode": "AI"}


class Api:
    def __init__(self, host: str, token: str | None = None):
        self.host, self.token = host.rstrip("/"), token

    def __call__(self, method: str, path: str, body=None, **query):
        url = self.host + path + ("?" + urllib.parse.urlencode(query) if query else "")
        headers = {"Content-Type": "application/json", "Accept": "application/json"}
        if self.token:
            headers["X-Authorization"] = "Bearer " + self.token
        data = None if body is None else json.dumps(body).encode()
        request = urllib.request.Request(url, data=data, headers=headers, method=method)
        try:
            with urllib.request.urlopen(request, timeout=30) as response:
                raw = response.read()
        except urllib.error.HTTPError as error:
            detail = error.read().decode("utf-8", "replace")[:400]
            raise RuntimeError(f"{method} {path} -> HTTP {error.code}: {detail}") from None
        if not raw:
            return None
        try:
            return json.loads(raw)
        except json.JSONDecodeError:
            return raw.decode()

    def find(self, path: str, name: str, field: str = "name", **query):
        page = 0
        while True:
            result = self("GET", path, pageSize=100, page=page, **query)
            for item in result["data"]:
                if item[field] == name:
                    return item
            if not result["hasNext"]:
                return None
            page += 1


# ------------------------------------------------------------------ RuleChain (T12)

# Chỉ số nóng (heat index) theo công thức Rothfusz của NWS, có hai hiệu chỉnh và công thức
# Steadman cho vùng dưới 80 °F. Mã chạy được với cả TBEL và JavaScript.
# Phải chia cho số thực (10.0): TBEL chia hai số nguyên sẽ bỏ phần lẻ.
HEAT_INDEX_SCRIPT = """function heatIndex(tc, rh) {
  var t = tc * 1.8 + 32;
  var simple = 0.5 * (t + 61.0 + (t - 68.0) * 1.2 + rh * 0.094);
  if ((simple + t) / 2.0 < 80) { return (simple - 32) / 1.8; }
  var hi = -42.379 + 2.04901523 * t + 10.14333127 * rh - 0.22475541 * t * rh
    - 0.00683783 * t * t - 0.05481717 * rh * rh + 0.00122874 * t * t * rh
    + 0.00085282 * t * rh * rh - 0.00000199 * t * t * rh * rh;
  if (rh < 13 && t >= 80 && t <= 112) {
    hi = hi - ((13 - rh) / 4.0) * Math.sqrt((17 - Math.abs(t - 95)) / 17.0);
  }
  if (rh > 85 && t >= 80 && t <= 87) {
    hi = hi + ((rh - 85) / 10.0) * ((87 - t) / 5.0);
  }
  return (hi - 32) / 1.8;
}
var out = {};
var best = -100;
var zone = "";
if (msg.temperature != null && msg.humidity != null) {
  var a = Math.round(heatIndex(msg.temperature, msg.humidity) * 10) / 10.0;
  out.heat_index_main = a;
  best = a;
  zone = "Node trung tâm";
}
if (msg.remote_temperature != null && msg.remote_humidity != null) {
  var b = Math.round(heatIndex(msg.remote_temperature, msg.remote_humidity) * 10) / 10.0;
  out.heat_index_remote = b;
  if (b > best) { best = b; zone = "Node từ xa"; }
}
out.heat_index = best;
out.hot_zone = zone;
metadata.fan_on = "" + msg.fan_on;
metadata.cloud_vent = "" + msg.cloud_vent;
return {msg: out, metadata: metadata, msgType: msgType};"""

HAS_READING = ("return (msg.temperature != null && msg.humidity != null) || "
               "(msg.remote_temperature != null && msg.remote_humidity != null);")
CLASSIFY = """var on = metadata.ss_hi_on == null ? 41 : parseFloat(metadata.ss_hi_on);
var off = metadata.ss_hi_off == null ? 39 : parseFloat(metadata.ss_hi_off);
if (msg.heat_index >= on) { return ['Nóng']; }
if (msg.heat_index <= off) { return ['An toàn']; }
return ['Vùng trễ'];"""
NEED_VENT = "return metadata.ss_auto_vent != 'false' && metadata.fan_on == 'false';"
STOP_VENT = "return metadata.cloud_vent == 'true';"
# Dữ liệu gửi bù sau khi mất mạng chỉ được lưu, không kích hoạt cảnh báo hay điều khiển.
RECENT = {
    "tbelScript": "var ts = parseLong(metadata.ts);\nreturn new Date().getTime() - ts < 60000;",
    "jsScript": "return new Date().getTime() - parseInt(metadata.ts) < 60000;",
}
ALARM_DETAILS = "return {heat_index: msg.heat_index, hot_zone: msg.hot_zone};"


def vent_script(on: bool) -> str:
    flag = "true" if on else "false"
    return ("return {msg: {method: 'setCloudVent', params: {on: %s}}, metadata: metadata, "
            "msgType: 'RPC_CALL_FROM_SERVER_TO_DEVICE'};" % flag)


def script(code: str) -> dict:
    return {"tbelScript": code, "jsScript": code}


def details(code: str) -> dict:
    return {"alarmDetailsBuildTbel": code, "alarmDetailsBuildJs": code}


def build_chain_metadata(api: Api) -> dict:
    """Lấy cấu hình mặc định của chính server để tương thích nhiều phiên bản ThingsBoard."""
    components = {c["clazz"].rsplit(".", 1)[-1]: c for c in
                  api("GET", "/api/components", componentTypes="FILTER,ENRICHMENT,TRANSFORMATION,ACTION")}
    nodes, connections, index = [], [], {}

    def node(name, clazz, x, y, note="", **config):
        component = components[clazz]
        default = component["configurationDescriptor"]["nodeDefinition"]["defaultConfiguration"]
        item = {"type": component["clazz"], "name": name, "configuration": {**default, **config},
                "additionalInfo": {"layoutX": x, "layoutY": y, "description": note}}
        if "configurationVersion" in component:
            item["configurationVersion"] = component["configurationVersion"]
        index[name] = len(nodes)
        nodes.append(item)

    def link(source, target, relation):
        connections.append({"fromIndex": index[source], "toIndex": index[target], "type": relation})

    node("Phân loại bản tin", "TbMsgTypeSwitchNode", 78, 300)
    node("Lưu telemetry", "TbMsgTimeseriesNode", 468, 60)
    node("Lưu attribute", "TbMsgAttributesNode", 468, 130, scope="CLIENT_SCOPE")
    node("Gửi lệnh xuống thiết bị", "TbSendRPCRequestNode", 2145, 300, "Lệnh từ dashboard và từ RuleChain")
    node("Dữ liệu còn mới?", "TbJsFilterNode", 468, 300, "Bỏ qua dữ liệu gửi bù", **RECENT)
    node("Có nhiệt độ, độ ẩm?", "TbJsFilterNode", 741, 300, **script(HAS_READING))
    node("Đọc ngưỡng", "TbGetAttributesNode", 1014, 300, "hi_on, hi_off, auto_vent (server attribute)",
         fetchTo="METADATA", serverAttributeNames=list(SERVER_ATTRIBUTES), tellFailureIfAbsent=False)
    node("Tính chỉ số nóng", "TbTransformMsgNode", 1287, 300, "Heat index của NWS cho cả hai node",
         **script(HEAT_INDEX_SCRIPT))
    node("Lưu chỉ số nóng", "TbMsgTimeseriesNode", 1287, 420)
    node("So ngưỡng có trễ", "TbJsSwitchNode", 1560, 300, **script(CLASSIFY))
    node("Tạo cảnh báo nóng", "TbCreateAlarmNode", 1846, 60, alarmType=ALARM_HEAT, severity="CRITICAL",
         **details(ALARM_DETAILS))
    node("Quạt đang tắt?", "TbJsFilterNode", 1846, 180, **script(NEED_VENT))
    node("Lệnh bật thông gió", "TbTransformMsgNode", 2145, 180, **script(vent_script(True)))
    node("Xóa cảnh báo nóng", "TbClearAlarmNode", 1846, 540, alarmType=ALARM_HEAT, **details(ALARM_DETAILS))
    node("Đang thông gió theo server?", "TbJsFilterNode", 1846, 420, **script(STOP_VENT))
    node("Lệnh dừng thông gió", "TbTransformMsgNode", 2145, 420, **script(vent_script(False)))
    node("Cảnh báo mất kết nối", "TbCreateAlarmNode", 468, 480, alarmType=ALARM_OFFLINE, severity="MAJOR",
         **details("return {};"))
    node("Xóa cảnh báo mất kết nối", "TbClearAlarmNode", 468, 560, alarmType=ALARM_OFFLINE, **details("return {};"))

    node("Kết quả AI gateway?", "TbJsFilterNode", 468, 680, "Bản tin có trường anomaly", **script("return msg.anomaly != null;"))
    node("Có bất thường?", "TbJsFilterNode", 741, 680, **script("return msg.anomaly == true;"))
    node("Tạo cảnh báo AI", "TbCreateAlarmNode", 1014, 640, alarmType=ALARM_AI, severity="MAJOR",
         **details("return {score: msg.anomaly_score, reason: msg.anomaly_reason};"))
    node("Xóa cảnh báo AI", "TbClearAlarmNode", 1014, 720, alarmType=ALARM_AI, **details("return {};"))

    link("Dữ liệu còn mới?", "Kết quả AI gateway?", "True")
    link("Kết quả AI gateway?", "Có bất thường?", "True")
    link("Có bất thường?", "Tạo cảnh báo AI", "True")
    link("Có bất thường?", "Xóa cảnh báo AI", "False")
    link("Phân loại bản tin", "Lưu telemetry", "Post telemetry")
    link("Phân loại bản tin", "Lưu attribute", "Post attributes")
    link("Phân loại bản tin", "Gửi lệnh xuống thiết bị", "RPC Request to Device")
    link("Phân loại bản tin", "Dữ liệu còn mới?", "Post telemetry")
    link("Phân loại bản tin", "Cảnh báo mất kết nối", "Inactivity Event")
    link("Phân loại bản tin", "Xóa cảnh báo mất kết nối", "Activity Event")
    link("Dữ liệu còn mới?", "Có nhiệt độ, độ ẩm?", "True")
    link("Có nhiệt độ, độ ẩm?", "Đọc ngưỡng", "True")
    link("Đọc ngưỡng", "Tính chỉ số nóng", "Success")
    link("Tính chỉ số nóng", "Lưu chỉ số nóng", "Success")
    link("Tính chỉ số nóng", "So ngưỡng có trễ", "Success")
    link("So ngưỡng có trễ", "Tạo cảnh báo nóng", "Nóng")
    link("So ngưỡng có trễ", "Quạt đang tắt?", "Nóng")
    link("Quạt đang tắt?", "Lệnh bật thông gió", "True")
    link("Lệnh bật thông gió", "Gửi lệnh xuống thiết bị", "Success")
    link("So ngưỡng có trễ", "Xóa cảnh báo nóng", "An toàn")
    link("So ngưỡng có trễ", "Đang thông gió theo server?", "An toàn")
    link("Đang thông gió theo server?", "Lệnh dừng thông gió", "True")
    link("Lệnh dừng thông gió", "Gửi lệnh xuống thiết bị", "Success")
    return {"firstNodeIndex": 0, "nodes": nodes, "connections": connections, "ruleChainConnections": None}


# ------------------------------------------------------------------ Dashboard (T11)

def build_dashboard(api: Api) -> dict:
    alias = str(uuid.uuid5(uuid.NAMESPACE_URL, "iot-env/alias"))
    widgets, layout = {}, {}

    def key(name, label, color="#2196f3", units=None, decimals=None, kind="timeseries", settings=None):
        return {"name": name, "type": kind, "label": label, "color": color, "settings": settings or {},
                "units": units, "decimals": decimals}

    def add(name, fqn, box, title, keys=None, target=False, tweak=None):
        widget_type = api("GET", "/api/widgetType", fqn="system." + fqn)
        config = json.loads(widget_type["descriptor"]["defaultConfig"])
        config["title"] = title
        if keys is not None:
            config["datasources"] = [{"type": "entity", "name": "", "entityAliasId": alias, "filterId": None,
                                      "dataKeys": keys}]
        if target:
            config["targetDevice"] = {"type": "entity", "entityAliasId": alias}
        if tweak:
            tweak(config)
        widget_id = str(uuid.uuid5(uuid.NAMESPACE_URL, "iot-env/" + name))
        col, row, size_x, size_y = box
        widgets[widget_id] = {"typeFullFqn": "system." + fqn, "type": widget_type["descriptor"]["type"],
                              "sizeX": size_x, "sizeY": size_y, "row": 0, "col": 0, "config": config, "id": widget_id}
        layout[widget_id] = {"sizeX": size_x, "sizeY": size_y, "row": row, "col": col}

    def card(name, label, box, data_key, icon, color, units="", decimals=1):
        def tweak(config):
            settings = config["settings"]
            settings.update(icon=icon, layout="square", iconSize=26)
            settings["iconColor"] = {"type": "constant", "color": color}
            settings["valueFont"] = {**settings["valueFont"], "size": 26}
            settings["labelFont"] = {**settings["labelFont"], "size": 14}
            config["units"], config["decimals"] = units, decimals
        add(name, "cards.value_card", box, label, [key(data_key, label, color, units, decimals)], tweak=tweak)

    def chart(name, title, box, keys, decimals=1):
        def tweak(config):
            config.update(title=title, showTitle=True, useDashboardTimewindow=True, displayTimewindow=False,
                          decimals=decimals)
        add(name, "time_series_chart", box, title, keys, tweak=tweak)

    def rpc(method):
        return {"method": method, "requestTimeout": 5000, "requestPersistent": False, "persistentPollingInterval": 1000}

    def fan_switch(config):
        base = {"action": "EXECUTE_RPC", "setAttribute": {"key": "state", "scope": "SERVER_SCOPE"},
                "putTimeSeries": {"key": "state"}}
        config["settings"] = {
            "initialState": {"action": "GET_TIME_SERIES", "defaultValue": False, "executeRpc": rpc("getFan"),
                             "getAttribute": {"key": "state", "scope": None}, "getTimeSeries": {"key": "fan_on"},
                             "dataToValue": {"type": "NONE", "compareToValue": True, "dataToValueFunction": ""}},
            "onUpdateState": {**base, "executeRpc": rpc("setFan"),
                              "valueToData": {"type": "CONSTANT", "constantValue": True, "valueToDataFunction": ""}},
            "offUpdateState": {**base, "executeRpc": rpc("setFan"),
                               "valueToData": {"type": "CONSTANT", "constantValue": False, "valueToDataFunction": ""}},
            "disabledState": {"action": "DO_NOTHING", "defaultValue": False,
                              "dataToValue": {"type": "NONE", "compareToValue": True, "dataToValueFunction": ""}},
            "layout": "right", "autoScale": True, "showLabel": True, "label": "Quạt (điều khiển tay)",
            "showIcon": True, "icon": "air",
        }

    def mode_button(mode, label, icon):
        def tweak(config):
            config["settings"] = {
                "onClickState": {"action": "EXECUTE_RPC", "executeRpc": rpc("setFanMode"),
                                 "setAttribute": {"key": "state", "scope": "SERVER_SCOPE"},
                                 "putTimeSeries": {"key": "state"},
                                 "valueToData": {"type": "CONSTANT", "constantValue": mode, "valueToDataFunction": ""}},
                "disabledState": {"action": "DO_NOTHING", "defaultValue": False,
                                  "dataToValue": {"type": "NONE", "compareToValue": True, "dataToValueFunction": ""}},
                "appearance": {"type": "outlined", "autoScale": True, "showLabel": True, "label": label,
                               "showIcon": True, "icon": icon, "iconSize": 24, "iconSizeUnit": "px",
                               "mainColor": "#305680", "backgroundColor": "#FFFFFF",
                               "customStyle": {"enabled": None, "hovered": None, "pressed": None,
                                               "activated": None, "disabled": None}},
            }
        return tweak

    card("t1", "Nhiệt độ node trung tâm", (0, 0, 4, 3), "temperature", "thermostat", "#e8590c", "°C")
    card("h1", "Độ ẩm node trung tâm", (4, 0, 4, 3), "humidity", "water_drop", "#1971c2", "%")
    card("t2", "Nhiệt độ node từ xa", (8, 0, 4, 3), "remote_temperature", "thermostat", "#c2255c", "°C")
    card("h2", "Độ ẩm node từ xa", (12, 0, 4, 3), "remote_humidity", "water_drop", "#0c8599", "%")
    card("hi", "Chỉ số nóng cao nhất", (16, 0, 4, 3), "heat_index", "whatshot", "#e03131", "°C")
    card("ai", "TinyML dự báo sau 30 s", (20, 0, 4, 3), "ai_class", "psychology", "#6741d9")

    add("switch", "single_switch", (0, 3, 8, 2), "Quạt", target=True, tweak=fan_switch)
    add("btn_ai", "command_button", (8, 3, 4, 2), "Chế độ AI", target=True, tweak=mode_button("AI", "Chế độ AI", "psychology"))
    add("btn_auto", "command_button", (12, 3, 4, 2), "Chế độ AUTO", target=True, tweak=mode_button("AUTO", "Chế độ AUTO", "autorenew"))
    card("mode", "Chế độ hiện tại", (16, 3, 4, 3), "fan_mode", "tune", "#305680")
    card("zone", "Khu vực nóng nhất", (20, 3, 4, 3), "hot_zone", "place", "#305680")
    chart("temp", "Nhiệt độ và chỉ số nóng (°C)", (0, 6, 12, 7), [
        key("temperature", "Node trung tâm", "#e8590c", "°C", 1), key("remote_temperature", "Node từ xa", "#c2255c", "°C", 1),
        key("heat_index", "Chỉ số nóng", "#862e9c", "°C", 1)])
    chart("humi", "Độ ẩm (%)", (12, 6, 12, 7), [
        key("humidity", "Node trung tâm", "#1971c2", "%", 1), key("remote_humidity", "Node từ xa", "#0c8599", "%", 1)])
    chart("link", "Chất lượng ESP-NOW", (0, 13, 12, 6), [
        key("remote_loss_pct", "Tỉ lệ mất mẫu (%)", "#e03131", "%", 2), key("remote_rtt_ms", "RTT (ms)", "#2f9e44", "ms", 1)], 2)

    def alarms(config):
        config["alarmSource"].update(type="entity", entityAliasId=alias, name="alarms")
        config["title"] = config["settings"]["alarmsTitle"] = "Cảnh báo"
    add("alarms", "alarm_widgets.alarms_table", (12, 13, 12, 6), "Cảnh báo", tweak=alarms)
    chart("anomaly", "Điểm bất thường do AI trên gateway chấm", (0, 19, 24, 5), [
        key("anomaly_score", "Điểm bất thường", "#6741d9", None, 2)], 2)

    configuration = {
        "description": "BTL IoT", "widgets": widgets,
        "states": {"default": {"name": DASHBOARD, "root": True, "layouts": {"main": {
            "widgets": layout, "gridSettings": {"backgroundColor": "#eeeeee", "columns": 24, "margin": 10,
                                                 "outerMargin": True, "backgroundSizeMode": "100%", "autoFillHeight": False,
                                                 "mobileAutoFillHeight": False, "mobileRowHeight": 70}}}}},
        "entityAliases": {alias: {"id": alias, "alias": DEVICE, "filter": {
            "type": "entityName", "resolveMultiple": False, "entityType": "DEVICE", "entityNameFilter": DEVICE}}},
        "filters": {},
        "timewindow": {"selectedTab": 0, "realtime": {"realtimeType": 0, "interval": 5000, "timewindowMs": 1800000},
                       "aggregation": {"type": "NONE", "limit": 5000}},
        "settings": {"stateControllerId": "entity", "showTitle": True, "showDashboardsSelect": False,
                     "showEntitiesSelect": False, "showDashboardTimewindow": True, "showDashboardExport": True,
                     "toolbarAlwaysOpen": True},
    }
    return {"title": DASHBOARD, "configuration": configuration}


# ------------------------------------------------------------------ Cảnh báo notification (T13)

def setup_notification(api: Api, chain_id: dict) -> None:
    template = api.find("/api/notification/templates", "IOT-ENV cảnh báo") or api("POST", "/api/notification/template", {
        "name": "IOT-ENV cảnh báo", "notificationType": "ALARM", "configuration": {"deliveryMethodsTemplates": {
            "WEB": {"method": "WEB", "enabled": True,
                    "subject": "${alarmType} - ${alarmStatus}",
                    "body": "Thiết bị ${alarmOriginatorName}: ${alarmType}, mức ${alarmSeverity}.",
                    "additionalConfig": {"icon": {"enabled": True, "icon": "whatshot", "color": "#e03131"}}}}}})
    target = api.find("/api/notification/targets", "IOT-ENV người nhận") or api("POST", "/api/notification/target", {
        "name": "IOT-ENV người nhận", "configuration": {"type": "PLATFORM_USERS", "usersFilter": {
            "type": "USER_LIST", "usersIds": [api("GET", "/api/auth/user")["id"]["id"]]}}})
    rule = api.find("/api/notification/rules", "IOT-ENV cảnh báo")
    if not rule:
        api("POST", "/api/notification/rule", {
            "name": "IOT-ENV cảnh báo", "enabled": True, "templateId": template["id"], "triggerType": "ALARM",
            "triggerConfig": {"triggerType": "ALARM", "alarmTypes": [ALARM_HEAT, ALARM_OFFLINE, ALARM_AI], "alarmSeverities": None,
                              "notifyOn": ["CREATED", "CLEARED"], "clearRule": None},
            "recipientsConfig": {"triggerType": "ALARM", "escalationTable": {"0": [target["id"]["id"]]}}})


def login(args) -> Api:
    api = Api(args.host)
    if args.jwt:
        api.token = getpass.getpass("JWT token: ").strip().removeprefix("Bearer ")
    else:
        user = args.user or input("Email CoreIOT: ").strip()
        api.token = api("POST", "/api/auth/login", {"username": user, "password": getpass.getpass("Mật khẩu: ")})["token"]
    return api


def login_arguments(parser: argparse.ArgumentParser) -> None:
    parser.add_argument("--host", default="https://app.coreiot.io")
    parser.add_argument("--user", help="email đăng nhập CoreIOT")
    parser.add_argument("--jwt", action="store_true", help="nhập JWT token thay cho mật khẩu")


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    login_arguments(parser)
    parser.add_argument("--export", type=Path, help="chỉ xuất file JSON để import bằng tay, không tạo gì trên server")
    parser.add_argument("--show-token", action="store_true", help="in access token của thiết bị ra màn hình")
    args = parser.parse_args()

    api = login(args)
    if args.export:
        args.export.mkdir(parents=True, exist_ok=True)
        chain = {"ruleChain": {"name": CHAIN, "type": "CORE", "firstRuleNodeId": None, "root": False, "debugMode": False,
                               "configuration": None, "additionalInfo": {"description": "BTL IoT"}},
                 "metadata": build_chain_metadata(api)}
        for name, content in (("rulechain.json", chain), ("dashboard.json", build_dashboard(api))):
            (args.export / name).write_text(json.dumps(content, ensure_ascii=False, indent=2), encoding="utf-8")
            print("Đã xuất", args.export / name)
        return 0

    print("[1/6] RuleChain")
    chain = api.find("/api/ruleChains", CHAIN) or api("POST", "/api/ruleChain", {
        "name": CHAIN, "type": "CORE", "debugMode": False, "root": False, "additionalInfo": {"description": "BTL IoT"}})
    metadata = build_chain_metadata(api)
    current = api("GET", f"/api/ruleChain/{chain['id']['id']}/metadata")
    if current["nodes"]:
        print("      đã có nội dung, giữ nguyên (xóa RuleChain trên web nếu muốn tạo lại)")
    else:
        body = {**metadata, "ruleChainId": chain["id"]}
        if "version" in current:
            body["version"] = current["version"]
        api("POST", "/api/ruleChain/metadata", body)

    print("[2/6] Device profile")
    profile = api.find("/api/deviceProfiles", PROFILE)
    if not profile:
        profile = api("POST", "/api/deviceProfile", {
            "name": PROFILE, "type": "DEFAULT", "transportType": "DEFAULT", "provisionType": "DISABLED",
            "defaultRuleChainId": chain["id"], "profileData": {
                "configuration": {"type": "DEFAULT"}, "transportConfiguration": {"type": "DEFAULT"},
                "provisionConfiguration": {"type": "DISABLED"}, "alarms": None}})

    print("[3/6] Thiết bị")
    device = api.find("/api/tenant/devices", DEVICE) or api("POST", "/api/device", {
        "name": DEVICE, "label": "Node trung tâm YoloUNO", "deviceProfileId": profile["id"]})
    device_id = device["id"]["id"]

    if not api.find("/api/deviceProfiles", REMOTE_PROFILE):
        api("POST", "/api/deviceProfile", {
            "name": REMOTE_PROFILE, "type": "DEFAULT", "transportType": "DEFAULT", "provisionType": "DISABLED",
            "profileData": {"configuration": {"type": "DEFAULT"}, "transportConfiguration": {"type": "DEFAULT"},
                            "provisionConfiguration": {"type": "DISABLED"}, "alarms": None}})
    gateway = api.find("/api/tenant/devices", GATEWAY) or api("POST", "/api/device", {
        "name": GATEWAY, "label": "IoT Gateway trên PC", "additionalInfo": {"gateway": True}})

    print("[4/6] Attribute")
    for scope, values in (("SERVER_SCOPE", SERVER_ATTRIBUTES), ("SHARED_SCOPE", SHARED_ATTRIBUTES)):
        existing = {a["key"] for a in api("GET", f"/api/plugins/telemetry/DEVICE/{device_id}/values/attributes/{scope}")}
        missing = {k: v for k, v in values.items() if k not in existing}
        if missing:
            api("POST", f"/api/plugins/telemetry/DEVICE/{device_id}/attributes/{scope}", missing)

    print("[5/6] Dashboard")
    dashboard = build_dashboard(api)
    if not api.find("/api/tenant/dashboards", DASHBOARD, "title"):
        api("POST", "/api/dashboard", dashboard)

    print("[6/6] Notification")
    try:
        setup_notification(api, chain["id"])
    except RuntimeError as error:
        print("      chưa tạo tự động được, hãy tạo tay theo docs/COREIOT.md:", error)

    if args.show_token:
        credentials = api("GET", f"/api/device/{device_id}/credentials")
        print("\nAccess token (không chia sẻ, không đưa lên GitHub):", credentials["credentialsId"])
        print("Token của gateway:", api("GET", f"/api/device/{gateway['id']['id']}/credentials")["credentialsId"])
    else:
        print(f"\nXong. Vào Devices > {DEVICE} > Copy access token để lấy token cho mạch (gateway: {GATEWAY}).")
    return 0


if __name__ == "__main__":
    try:
        raise SystemExit(main())
    except (RuntimeError, urllib.error.URLError) as error:
        print("Lỗi:", error, file=sys.stderr)
        raise SystemExit(1)
