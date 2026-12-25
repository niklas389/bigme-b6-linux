#!/usr/bin/env python3
"""A stand-in for BlueZ on a private bus (test_qt_bluetooth.py): fake_bluez.py ADDRESS LOG [hci0 path].
Adapter, a paired keyboard, and devices that appear with StartDiscovery: one that pairs without a code (its first
Connect fails), one that wants a code typed, one that wants the code compared, one without a name. Pair follows
BlueZ's rules seen on the reader: it needs a registered default agent and a pairable adapter. Calls go to LOG."""
import sys
import dbus
import dbus.mainloop.glib
import dbus.service
from gi.repository import GLib

dbus.mainloop.glib.DBusGMainLoop(set_as_default=True)
bus = dbus.bus.BusConnection(sys.argv[1])
LOG = open(sys.argv[2], "w", buffering=1)
A, D, P, O = "org.bluez.Adapter1", "org.bluez.Device1", "org.freedesktop.DBus.Properties", "org.freedesktop.DBus.ObjectManager"
HCI = "/org/bluez/hci0"
objs = {}
agent = {}


def log(*a):
    LOG.write(" ".join(str(x) for x in a) + "\n")


class Err(dbus.DBusException):
    def __init__(self, name):
        super().__init__(name)
        self._dbus_error_name = "org.bluez.Error." + name


class Obj(dbus.service.Object):
    def __init__(self, path, ifaces):
        super().__init__(bus, path)
        self.path, self.ifaces = path, ifaces
        objs[path] = self

    @dbus.service.method(P, in_signature="ssv")
    def Set(self, iface, name, value):
        log("set", name, bool(value))
        self.change(iface, name, value)

    def change(self, iface, name, value):
        self.ifaces[iface][name] = value
        self.PropertiesChanged(iface, {name: value}, [])

    @dbus.service.signal(P, signature="sa{sv}as")
    def PropertiesChanged(self, iface, changed, invalid): pass


class Root(dbus.service.Object):
    @dbus.service.method(O, out_signature="a{oa{sa{sv}}}")
    def GetManagedObjects(self):
        return {dbus.ObjectPath(p): {i: dbus.Dictionary(v, signature="sv") for i, v in o.ifaces.items()}
                for p, o in objs.items()}

    @dbus.service.signal(O, signature="oa{sa{sv}}")
    def InterfacesAdded(self, path, ifaces): pass

    @dbus.service.signal(O, signature="oas")
    def InterfacesRemoved(self, path, ifaces): pass


class Manager(dbus.service.Object):
    @dbus.service.method("org.bluez.AgentManager1", in_signature="os", sender_keyword="s")
    def RegisterAgent(self, path, cap, s=None):
        log("agent", cap)
        agent.update(path=path, s=s)

    @dbus.service.method("org.bluez.AgentManager1", in_signature="o")
    def RequestDefaultAgent(self, path): agent["default"] = True

    @dbus.service.method("org.bluez.AgentManager1", in_signature="o")
    def UnregisterAgent(self, path):
        log("agent gone")
        agent.clear()


class Adapter(Obj):
    @dbus.service.method(A)
    def StartDiscovery(self):
        log("search")
        for i, (name, icon) in enumerate((("Air Keys", "input-keyboard"), ("Code Keys", "input-keyboard"),
                                          ("Phone X", "phone"), (None, None))):
            GLib.timeout_add(100 * i, lambda i=i, n=name, ic=icon: device(0x10 + i, n, ic) and False)

    @dbus.service.method(A)
    def StopDiscovery(self): log("search end")

    @dbus.service.method(A, in_signature="o")
    def RemoveDevice(self, path):
        log("remove", path[-2:])
        o = objs.pop(path)
        root.InterfacesRemoved(path, [D])
        o.remove_from_connection()


class Device(Obj):
    tries = 0

    @dbus.service.method(D, async_callbacks=("ok", "fail"))
    def Pair(self, ok, fail):
        name = self.ifaces[D]["Name"]
        log("pair", name)
        self.fail = fail
        if not agent.get("default") or not objs[HCI].ifaces[A]["Pairable"]:
            return fail(Err("AuthenticationFailed"))

        def done(*_):
            self.change(D, "Paired", True)
            ok()

        def no(e):
            log("agent said", e.get_dbus_name())
            fail(Err("AuthenticationFailed"))
        ag = dbus.Interface(bus.get_object(agent["s"], agent["path"], introspect=False), "org.bluez.Agent1")
        me = dbus.ObjectPath(self.path)
        if name == "Air Keys":
            # a question about another device must be refused
            ag.RequestAuthorization(dbus.ObjectPath(HCI + "/dev_00"), reply_handler=lambda: log("BAD: accepted"),
                                    error_handler=lambda e: (log("other device:", e.get_dbus_name()), done()))
        elif name == "Code Keys":
            ag.DisplayPasskey(me, dbus.UInt32(4711), dbus.UInt16(0), reply_handler=lambda: None, error_handler=no)
        else:
            ag.RequestConfirmation(me, dbus.UInt32(123456), reply_handler=done, error_handler=no)

    @dbus.service.method(D)
    def CancelPairing(self):
        log("cancel")
        self.fail(Err("AuthenticationCanceled"))

    @dbus.service.method(D)
    def Connect(self):
        log("connect", self.ifaces[D]["Name"])
        self.tries += 1
        if self.tries == 1 and self.ifaces[D]["Name"] == "Air Keys":
            raise Err("Failed")
        self.change(D, "Connected", True)

    @dbus.service.method(D)
    def Disconnect(self):
        log("disconnect")
        self.change(D, "Connected", False)


def device(n, name, icon, **kw):
    path = HCI + "/dev_02_00_00_00_00_%02X" % n
    if path in objs: return True
    d = {"Address": "02:00:00:00:00:%02X" % n, "Paired": False, "Connected": False, "Trusted": False, **kw}
    if name: d.update(Name=name, Icon=icon)
    o = Device(path, {D: d, "org.bluez.Battery1": {"Percentage": dbus.Byte(80)}} if name == "Old Keys" else {D: d})
    root.InterfacesAdded(path, {k: dbus.Dictionary(v, signature="sv") for k, v in o.ifaces.items()})
    return True


root = Root(bus, "/")
Manager(bus, "/org/bluez")
Adapter(HCI, {A: {"Powered": True, "Pairable": False, "Address": "02:00:00:00:00:01"}})
if "nodev" not in sys.argv: device(2, "Old Keys", "input-keyboard", Paired=True, Connected=True)
name = dbus.service.BusName("org.bluez", bus)
log("ready")
GLib.MainLoop().run()
