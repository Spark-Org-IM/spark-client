#!/usr/bin/env python3
"""UnifiedPush D-Bus smoke test, run inside dbus-run-session.

Covers two paths against a fake Distributor2 service:
  1. RegisterUnifiedPush (through the test helper) sends Distributor2.Register
     and receives Connector2.Message / NewEndpoint callbacks while waiting.
  2. `spark-client --unifiedpush-bg` owns the Connector2 service name, answers
     Message (echoing the id) and NewEndpoint, persists the endpoint, then exits.
"""
import os
import subprocess
import sys
import tempfile
import time

import dbus
import dbus.mainloop.glib
import dbus.service
from gi.repository import GLib

DISTRIBUTOR = "org.unifiedpush.Distributor.fake"
CONNECTOR = "org.sparkorg.Spark.Push"
CONNECTOR_PATH = "/org/unifiedpush/Connector"
CONNECTOR_IFACE = "org.unifiedpush.Connector2"
DISTRIBUTOR_PATH = "/org/unifiedpush/Distributor"
DISTRIBUTOR_IFACE = "org.unifiedpush.Distributor2"
TOKEN = "11111111-2222-4333-8444-555555555555"
ENDPOINT = "https://push.example/fake-endpoint"
MESSAGE = (
    '{"event":"notice.publish","notice":{"id":42,"title":"Push test",'
    '"body":"Hello from the fake distributor","level":"info"}}'
)

dbus.mainloop.glib.DBusGMainLoop(set_as_default=True)


def write_config(path):
    with open(path, "w", encoding="utf-8") as handle:
        handle.write(
            "[push]\n"
            "enabled = true\n"
            "prompted = true\n"
            f'distributor = "{DISTRIBUTOR}"\n'
            f'token = "{TOKEN}"\n'
            'endpoint = ""\n'
            'seen_ids = ["n42"]\n'
        )


def call_async(bus, dest, path, iface, method, signature, args,
               reply_handler, error_handler):
    bus.call_async(
        dest, path, iface, method, signature, args,
        reply_handler=reply_handler, error_handler=error_handler,
        timeout=5.0,
    )


class Harness:
    def __init__(self, bus):
        self.bus = bus
        self.loop = GLib.MainLoop()
        self.error = None
        self.done = False
        self.state = {}

    def fail(self, message):
        self.error = message
        self.done = True
        self.loop.quit()

    def finish(self):
        self.done = True
        self.loop.quit()

    def run(self, timeout=15):
        def on_timeout():
            self.fail("timed out waiting for D-Bus callbacks")
            return False

        source = GLib.timeout_add_seconds(timeout, on_timeout)
        self.loop.run()
        GLib.source_remove(source)
        if self.error:
            raise RuntimeError(self.error)


class FakeDistributor(dbus.service.Object):
    def __init__(self, bus, harness):
        self.harness = harness
        super().__init__(bus, DISTRIBUTOR_PATH)

    @dbus.service.method(DISTRIBUTOR_IFACE, in_signature="a{sv}",
                         out_signature="a{sv}")
    def Register(self, args):
        harness = self.harness
        service = str(args.get("service", ""))
        token = str(args.get("token", ""))
        harness.state["register"] = {
            "service": service,
            "token": token,
            "description": str(args.get("description", "")),
        }
        if service != CONNECTOR:
            harness.fail(f"Register service={service!r}, expected {CONNECTOR}")
        elif token != TOKEN:
            harness.fail(f"Register token={token!r}, expected {TOKEN}")
        else:
            GLib.idle_add(self._call_message, token)
        return {"success": "REGISTRATION_SUCCEEDED"}

    @dbus.service.method(DISTRIBUTOR_IFACE, in_signature="a{sv}",
                         out_signature="a{sv}")
    def Unregister(self, args):
        return {}

    def _call_message(self, token):
        harness = self.harness
        payload = dbus.ByteArray(MESSAGE.encode("utf-8"))
        call_async(
            harness.bus, CONNECTOR, CONNECTOR_PATH, CONNECTOR_IFACE,
            "Message", "a{sv}",
            [{"token": dbus.String(token), "message": payload,
              "id": dbus.String("reg-msg-1")}],
            self._message_reply, self._call_error,
        )
        return False

    def _message_reply(self, reply):
        harness = self.harness
        if str(reply.get("id", "")) != "reg-msg-1":
            harness.fail(f"Message id reply={reply!r}")
            return
        harness.state["message_replied"] = True
        token = harness.state["register"]["token"]
        call_async(
            harness.bus, CONNECTOR, CONNECTOR_PATH, CONNECTOR_IFACE,
            "NewEndpoint", "a{sv}",
            [{"token": dbus.String(token),
              "endpoint": dbus.String(ENDPOINT)}],
            self._endpoint_reply, self._call_error,
        )

    def _endpoint_reply(self, reply):
        harness = self.harness
        harness.state["endpoint_replied"] = True
        harness.finish()

    def _call_error(self, error):
        self.harness.fail(f"Connector call failed: {error}")


def run_register_phase(bus, helper, config_path):
    write_config(config_path)
    harness = Harness(bus)
    bus_name = dbus.service.BusName(DISTRIBUTOR, bus)
    distributor = FakeDistributor(bus, harness)
    proc = subprocess.Popen(
        [helper, config_path],
        stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True,
    )
    try:
        harness.run()
        out, err = proc.communicate(timeout=5)
        if proc.returncode != 0:
            raise RuntimeError(
                f"register helper failed ({proc.returncode}): {out} {err}")
        if "ok=1" not in out or ENDPOINT not in out:
            raise RuntimeError(f"unexpected helper output: {out!r}")
        text = open(config_path, encoding="utf-8").read()
        if ENDPOINT not in text:
            raise RuntimeError("NewEndpoint was not persisted to the config")
        if not harness.state.get("message_replied"):
            raise RuntimeError("Message reply was not observed")
    finally:
        if proc.poll() is None:
            proc.kill()
            proc.wait()
        del distributor
        del bus_name


def wait_for_name(bus, name, timeout=5.0):
    deadline = time.monotonic() + timeout
    while time.monotonic() < deadline:
        names = bus.call_blocking(
            "org.freedesktop.DBus", "/org/freedesktop/DBus",
            "org.freedesktop.DBus", "ListNames", "", (),
        )
        if name in [str(item) for item in names]:
            return True
        time.sleep(0.05)
    return False


def run_background_phase(bus, spark_client, config_path):
    write_config(config_path)
    proc = subprocess.Popen(
        [spark_client, "--config", config_path, "--unifiedpush-bg"],
        stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True,
    )
    try:
        if not wait_for_name(bus, CONNECTOR):
            raise RuntimeError("spark-client --unifiedpush-bg did not own "
                               f"{CONNECTOR}")
        harness = Harness(bus)
        replies = {}

        def on_message(reply):
            replies["message"] = str(reply.get("id", ""))

        def on_endpoint(reply):
            replies["endpoint"] = True

        def on_error(error):
            harness.fail(f"background Connector call failed: {error}")

        def maybe_finish():
            if "message" in replies and replies.get("endpoint"):
                harness.finish()

        def message_reply(reply):
            on_message(reply)
            maybe_finish()

        def endpoint_reply(reply):
            on_endpoint(reply)
            maybe_finish()

        payload = dbus.ByteArray(MESSAGE.encode("utf-8"))
        call_async(
            bus, CONNECTOR, CONNECTOR_PATH, CONNECTOR_IFACE, "Message",
            "a{sv}",
            [{"token": dbus.String(TOKEN), "message": payload,
              "id": dbus.String("bg-msg-1")}],
            message_reply, on_error,
        )
        call_async(
            bus, CONNECTOR, CONNECTOR_PATH, CONNECTOR_IFACE, "NewEndpoint",
            "a{sv}",
            [{"token": dbus.String(TOKEN), "endpoint": dbus.String(ENDPOINT)}],
            endpoint_reply, on_error,
        )
        harness.run()
        if replies.get("message") != "bg-msg-1":
            raise RuntimeError(f"Message did not echo id: {replies!r}")
        out, err = proc.communicate(timeout=5)
        if proc.returncode != 0:
            raise RuntimeError(
                f"background process failed ({proc.returncode}): {out} {err}")
        text = open(config_path, encoding="utf-8").read()
        if ENDPOINT not in text:
            raise RuntimeError("background NewEndpoint was not persisted")
        # The process must exit by itself shortly after handling the calls.
        deadline = time.monotonic() + 5
        while proc.poll() is None and time.monotonic() < deadline:
            time.sleep(0.05)
        if proc.poll() is None:
            raise RuntimeError("spark-client --unifiedpush-bg did not exit")
    finally:
        if proc.poll() is None:
            proc.kill()
            proc.wait()


def main():
    if len(sys.argv) != 3:
        print("usage: test_push_dbus.py <spark-client> <register-helper>",
              file=sys.stderr)
        return 2
    spark_client, helper = sys.argv[1], sys.argv[2]
    bus = dbus.SessionBus()
    with tempfile.TemporaryDirectory(prefix="spark-push-dbus-") as temp:
        run_register_phase(bus, helper, os.path.join(temp, "register.toml"))
        run_background_phase(bus, spark_client,
                             os.path.join(temp, "background.toml"))
    print("push dbus smoke test passed")
    return 0


if __name__ == "__main__":
    sys.exit(main())
