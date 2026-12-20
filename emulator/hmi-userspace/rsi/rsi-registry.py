#!/usr/bin/env python3
"""Local RSI registry for the HMI userspace bench. No vehicle connection."""
import base64
import hashlib
import json
import socket
import struct
import threading
from urllib.parse import urlparse

HOST = "127.0.0.1"
PORT = 8443
GUID = "258EAFA5-E914-47DA-95CA-C5AB0DC85B11"

HVAC_SERVICE = {
    "id": "hvac",
    "name": "hvac",
    "uri": "/api/v1/hvac/",
    "host": "127.0.0.1",
    "port": 8443,
}
ROOT = {"data": [HVAC_SERVICE], "total": 1, "offset": 0}
HVAC_RESOURCES = {
    "data": [
        {"id": "rows", "name": "rows", "uri": "/api/v1/hvac/rows/"},
        {"id": "zones", "name": "zones", "uri": "/api/v1/hvac/zones/"},
        {"id": "generalSettings", "name": "generalSettings", "uri": "/api/v1/hvac/generalSettings/"},
        {"id": "valueControls", "name": "valueControls", "uri": "/api/v1/hvac/valueControls/"},
        {"id": "switchControls", "name": "switchControls", "uri": "/api/v1/hvac/switchControls/"},
    ],
    "total": 5,
    "offset": 0,
}
FRONT_AUTO = {
    "id": "frontAuto",
    "name": "frontAuto",
    "uri": "/api/v1/hvac/switchControls/frontAuto/",
    "switchValue": "off",
}
# RowsNotifier sets climate status true only when this switch is "on".
# The 1-zone temperature stamp shows the number only while climate status is true.
SYSTEM_ACTIVATION = {
    "id": "systemActivationfrontRow",
    "name": "systemActivationfrontRow",
    "uri": "/api/v1/hvac/switchControls/systemActivationfrontRow/",
    "switchValue": "on",
}
FRONT_TEMP = {
    "id": "frontTemp",
    "name": "frontTemp",
    "uri": "/api/v1/hvac/valueControls/frontTemp/",
    "currentValue": 21.0,
    "minValue": 16.0,
    "maxValue": 30.0,
    "resolution": 0.5,
    "unitTemperature": "C",
}
FRONT_ROW_REF = {
    "id": "frontRow",
    "name": "frontRow",
    "uri": "/api/v1/hvac/rows/frontRow/",
    "location": "frontRow",
}
FRONT_ZONE = {
    "id": "frontFull",
    "name": "frontFull",
    "uri": "/api/v1/hvac/zones/frontFull/",
    "location": "fullRow",
    "memberOfRow": FRONT_ROW_REF,
    "autoMode": FRONT_AUTO,
    "temperature": FRONT_TEMP,
}
FRONT_ROW = {
    "id": "frontRow",
    "name": "frontRow",
    "uri": "/api/v1/hvac/rows/frontRow/",
    "location": "frontRow",
    "zones": [FRONT_ZONE],
    "systemActivation": SYSTEM_ACTIVATION,
}
ROWS = {"data": [FRONT_ROW], "total": 1, "offset": 0}
ZONES = {"data": [FRONT_ZONE], "total": 1, "offset": 0}
GENERAL = {
    "id": "generalSettings",
    "name": "generalSettings",
    "uri": "/api/v1/hvac/generalSettings/",
}


def log(msg):
    print(msg, flush=True)


def path_of(event):
    path = event or "/"
    if "://" in path:
        path = urlparse(path).path or "/"
    path = path.split("#", 1)[0].split("?", 1)[0]
    if path.startswith("/hvac"):
        path = "/api/v1" + path
    return path


def payload_for(event):
    path = path_of(event)
    if not path.endswith("/") and path.count("/") <= 3:
        path = path + "/"
    if path in ("/", "/api/", "/api/v1/", "/api/v1"):
        return ROOT
    if path.startswith("/api/v1/hvac/rows/") and path.rstrip("/") != "/api/v1/hvac/rows":
        return FRONT_ROW
    if path.startswith("/api/v1/hvac/rows"):
        return ROWS
    if path.startswith("/api/v1/hvac/zones/") and path.rstrip("/") != "/api/v1/hvac/zones":
        return FRONT_ZONE
    if path.startswith("/api/v1/hvac/zones"):
        return ZONES
    if path.startswith("/api/v1/hvac/generalSettings/") and path.rstrip("/") != "/api/v1/hvac/generalSettings":
        return GENERAL
    if path.startswith("/api/v1/hvac/generalSettings"):
        return {"data": [GENERAL], "total": 1, "offset": 0}
    if path.rstrip("/").endswith("/switchControls/frontAuto"):
        return FRONT_AUTO
    if path.rstrip("/").endswith("/switchControls/systemActivationfrontRow"):
        return SYSTEM_ACTIVATION
    if path.rstrip("/").endswith("/valueControls/frontTemp"):
        return FRONT_TEMP
    if path.startswith("/api/v1/hvac/valueControls"):
        return {"data": [FRONT_TEMP], "total": 1, "offset": 0}
    if path.startswith("/api/v1/hvac/switchControls"):
        return {"data": [FRONT_AUTO, SYSTEM_ACTIVATION], "total": 2, "offset": 0}
    if path.startswith("/api/v1/hvac/") and path.rstrip("/").count("/") >= 5:
        leaf = path.rstrip("/").split("/")[-1]
        return {"id": leaf, "name": leaf, "uri": path}
    if path.startswith("/api/v1/hvac/") and path.rstrip("/") != "/api/v1/hvac":
        return {"data": [], "total": 0, "offset": 0}
    if path.startswith("/api/v1/hvac"):
        return HVAC_RESOURCES
    return ROOT


def ws_payload_for(event):
    """Websocket list updates carry the array in data. Element updates carry the object."""
    body = payload_for(event)
    path = path_of(event)
    if path.startswith("/api/v1/hvac/") and path.rstrip("/").count("/") >= 5:
        return body
    if isinstance(body, dict) and "data" in body and isinstance(body["data"], list):
        return body["data"]
    return body


def recv_http(conn):
    data = b""
    while b"\r\n\r\n" not in data:
        chunk = conn.recv(4096)
        if not chunk:
            return b""
        data += chunk
        if len(data) > 65536:
            return b""
    return data


def ws_accept(key):
    digest = hashlib.sha1((key + GUID).encode("ascii")).digest()
    return base64.b64encode(digest).decode("ascii")


def ws_send(conn, payload):
    raw = payload.encode("utf-8")
    header = bytearray([0x81])
    n = len(raw)
    if n < 126:
        header.append(n)
    elif n < 65536:
        header.append(126)
        header.extend(struct.pack("!H", n))
    else:
        header.append(127)
        header.extend(struct.pack("!Q", n))
    conn.sendall(header + raw)


def ws_recv(conn):
    hdr = conn.recv(2)
    if len(hdr) < 2:
        return None
    opcode = hdr[0] & 0x0F
    masked = hdr[1] & 0x80
    n = hdr[1] & 0x7F
    if n == 126:
        ext = conn.recv(2)
        if len(ext) < 2:
            return None
        n = struct.unpack("!H", ext)[0]
    elif n == 127:
        ext = conn.recv(8)
        if len(ext) < 8:
            return None
        n = struct.unpack("!Q", ext)[0]
    mask = conn.recv(4) if masked else b""
    data = b""
    while len(data) < n:
        chunk = conn.recv(n - len(data))
        if not chunk:
            return None
        data += chunk
    if masked:
        data = bytes(b ^ mask[i % 4] for i, b in enumerate(data))
    if opcode == 0x8:
        return None
    if opcode == 0x9:
        conn.sendall(bytes([0x8A, len(data)]) + data)
        return ""
    return data.decode("utf-8", "replace")


def handle(conn):
    try:
        while True:
            req = recv_http(conn)
            if not req:
                return
            if not handle_http(conn, req):
                return
    finally:
        conn.close()


def handle_http(conn, req):
        text = req.decode("latin1", "replace")
        first = text.split("\r\n", 1)[0]
        log("rsi request " + first)
        headers = {}
        for line in text.split("\r\n")[1:]:
            if ":" in line:
                k, v = line.split(":", 1)
                headers[k.strip().lower()] = v.strip()
        if headers.get("upgrade", "").lower() == "websocket":
            key = headers.get("sec-websocket-key", "")
            accept = ws_accept(key)
            resp = (
                "HTTP/1.1 101 Switching Protocols\r\n"
                "Upgrade: websocket\r\n"
                "Connection: Upgrade\r\n"
                "Sec-WebSocket-Accept: %s\r\n"
                "\r\n" % accept
            )
            conn.sendall(resp.encode("ascii"))
            log("rsi websocket open")
            while True:
                msg = ws_recv(conn)
                if msg is None:
                    break
                if msg == "":
                    continue
                log("rsi ws " + msg[:400])
                try:
                    obj = json.loads(msg)
                except ValueError:
                    continue
                if obj.get("type") == "subscribe":
                    event = obj.get("event", "/api/v1/")
                    data = ws_payload_for(event)
                    reply = {
                        "type": "subscribe",
                        "event": event,
                        "status": "ok",
                        "data": data,
                    }
                    ws_send(conn, json.dumps(reply))
                    ws_send(conn, json.dumps({
                        "type": "data",
                        "event": event,
                        "data": data,
                    }))
                    log("rsi reply " + event)
                elif obj.get("type") == "unsubscribe":
                    event = obj.get("event", "")
                    ws_send(conn, json.dumps({
                        "type": "unsubscribe",
                        "event": event,
                        "status": "ok",
                    }))
            return False
        parts = first.split(" ")
        path = parts[1] if len(parts) > 1 else "/"
        payload = payload_for(path)
        if isinstance(payload, dict) and "data" not in payload:
            payload = {"status": "ok", "data": payload}
        elif isinstance(payload, dict):
            payload = dict(payload)
            payload["status"] = "ok"
        body = json.dumps(payload).encode("utf-8")
        resp = (
            "HTTP/1.1 200 OK\r\n"
            "Content-Type: application/json\r\n"
            "Content-Length: %d\r\n"
            "Connection: keep-alive\r\n"
            "\r\n" % len(body)
        )
        conn.sendall(resp.encode("ascii") + body)
        return True


def main():
    sock = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
    sock.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
    sock.bind((HOST, PORT))
    sock.listen(16)
    log("rsi registry listening on %s:%d" % (HOST, PORT))
    while True:
        conn, _addr = sock.accept()
        threading.Thread(target=handle, args=(conn,), daemon=True).start()


if __name__ == "__main__":
    main()
