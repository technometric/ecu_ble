"""USB control panel for the FLASHPRO ESP32 Classic diagnostic simulator."""

import json
import tkinter as tk
from time import monotonic
from tkinter import ttk

import serial
from serial.tools import list_ports


# label, JSON key, minimum, maximum, decimal places
SENSORS = {
    "Engine": [
        ("RPM", "rpm", 0, 14000, 0),
        ("Pengapian (°)", "ign_deg", -64, 64, 1),
        ("Injeksi (ms)", "inj_ms", 0, 30, 3),
        ("Mode ECU", "mode", 0, 20, 0),
        ("Kecepatan (km/h)", "vss", 0, 200, 0),
        ("Aki (V)", "bat", 0, 18, 2),
    ],
    "Air & suhu": [
        ("TPS (°)", "tps_deg", 0, 90, 1),
        ("TPS (V)", "tps_v", 0, 5, 4),
        ("ECT (°C)", "ect_c", -40, 130, 1),
        ("ECT (V)", "ect_v", 0, 5, 4),
        ("IAT (°C)", "iat_c", -40, 130, 1),
        ("IAT (V)", "iat_v", 0, 5, 4),
        ("MAP (kPa)", "map_kpa", 0, 120, 0),
        ("MAP (V)", "map_v", 0, 5, 4),
    ],
    "Bahan bakar": [
        ("O2 (V)", "o2_v", 0, 5, 4),
        ("O2 response", "o2_raw", 0, 5, 4),
        ("AFR", "afr", 0, 25, 2),
        ("STF", "stf", 0, 2, 4),
    ],
}
SWITCHES = {
    "Starter": "starter",
    "Side stand": "sideStand",
    "Bank angle": "bankAngle",
    "Fuel pump": "fuelPump",
    "Fan": "fan",
}
FAULTS = ("7-2  ECT / EOT", "8-1  TPS", "12-1  Injector")


class Panel:
    def __init__(self, root):
        self.root = root
        self.port = None
        self.buffer = bytearray()
        self.pending_values = {}
        self.pending_mask = None
        self.sync_values = False
        self.next_sync = 0.0
        self.synchronizing = False
        self.sliders = {}
        self.switches = {}
        self.faults = []
        self.profiles = []
        self.status = tk.StringVar(value="Pilih port USB ESP32.")
        self.port_name = tk.StringVar()
        root.title("FLASHPRO · Honda Diagnostic Simulator")
        root.geometry("740x575")
        root.minsize(560, 530)
        root.protocol("WM_DELETE_WINDOW", self.close)
        style = ttk.Style(root)
        style.theme_use("clam")
        style.configure("Title.TLabel", font=("TkDefaultFont", 18, "bold"), foreground="#114D67")
        style.configure("Status.TLabel", foreground="#114D67")

        body = ttk.Frame(root, padding=16)
        body.pack(fill="both", expand=True)
        ttk.Label(body, text="Honda Diagnostic Simulator", style="Title.TLabel").pack(anchor="w")
        row = ttk.Frame(body)
        row.pack(fill="x", pady=(8, 0))
        self.ports = ttk.Combobox(row, textvariable=self.port_name)
        self.ports.pack(side="left", fill="x", expand=True)
        ttk.Button(row, text="Refresh port", command=self.refresh_ports).pack(side="left", padx=6)
        self.connect_button = ttk.Button(row, text="Hubungkan", command=self.toggle_port)
        self.connect_button.pack(side="left")
        ttk.Label(body, textvariable=self.status, style="Status.TLabel").pack(fill="x", pady=(8, 6))
        profile_row = ttk.Frame(body)
        profile_row.pack(fill="x", pady=(0, 4))
        ttk.Label(profile_row, text="Profil ECU").pack(side="left", padx=(0, 10))
        self.profile_picker = ttk.Combobox(profile_row, state="disabled")
        self.profile_picker.pack(side="left", fill="x", expand=True)
        self.profile_picker.bind("<<ComboboxSelected>>", self.change_profile)
        self.profile_detail = tk.StringVar(value="Hubungkan USB untuk memilih satu dari sembilan tipe.")
        ttk.Label(body, textvariable=self.profile_detail).pack(anchor="w", pady=(0, 9))

        tabs = ttk.Notebook(body)
        tabs.pack(fill="both", expand=True)
        for group, fields in SENSORS.items():
            pane = ttk.Frame(tabs, padding=10)
            tabs.add(pane, text=group)
            pane.columnconfigure(1, weight=1)
            for index, (text, key, low, high, decimals) in enumerate(fields):
                ttk.Label(pane, text=text).grid(row=index, column=0, sticky="w", pady=5)
                number = tk.StringVar(value="—")
                slider = ttk.Scale(
                    pane, from_=low, to=high,
                    command=lambda value, k=key: self.slider_changed(k, value)
                )
                self.sliders[key] = (slider, number, decimals)
                slider.grid(row=index, column=1, sticky="ew", padx=12)
                ttk.Label(pane, textvariable=number, width=10).grid(row=index, column=2, sticky="e")

        switches = ttk.Frame(tabs, padding=10)
        tabs.add(switches, text="Switch & gigi")
        self.gear = self.add_option(switches, 0, "Posisi gigi", ("N", "1", "2", "3", "4", "5", "6"), self.change_gear)
        for index, (label, key) in enumerate(SWITCHES.items(), start=1):
            self.switches[key] = self.add_option(
                switches, index, label, ("OFF", "ON"),
                lambda value, k=key: self.pending_values.update({k: value})
            )

        dtc = ttk.Frame(tabs, padding=12)
        tabs.add(dtc, text="DTC")
        for label in FAULTS:
            flag = tk.BooleanVar()
            ttk.Checkbutton(dtc, text=label, variable=flag, command=self.change_faults).pack(anchor="w", pady=5)
            self.faults.append(flag)
        ttk.Label(dtc, text="Gunakan Read DTC di APK untuk membaca pilihan di atas.").pack(anchor="w", pady=10)
        ttk.Button(body, text="Pulihkan nilai contoh", command=self.restore_defaults).pack(anchor="e", pady=(10, 0))
        self.refresh_ports()
        root.after(60, self.poll)

    def add_option(self, parent, row, label, options, changed):
        ttk.Label(parent, text=label).grid(row=row, column=0, sticky="w", pady=6, padx=(0, 12))
        value = tk.StringVar()
        combo = ttk.Combobox(parent, textvariable=value, values=options, state="readonly", width=10)
        combo.grid(row=row, column=1, sticky="w")
        combo.bind("<<ComboboxSelected>>", lambda _: changed(value.get()))
        return value

    def refresh_ports(self):
        ports = [item.device for item in list_ports.comports()]
        self.ports.configure(values=ports)
        if ports and not self.port_name.get():
            self.port_name.set(ports[0])

    def toggle_port(self):
        if self.port is not None:
            self.disconnect("USB terputus.")
            return
        try:
            # Set modem-control lines before opening to avoid holding the ESP32 in reset.
            port = serial.Serial(baudrate=115200, timeout=0, write_timeout=0.15)
            port.port = self.port_name.get().strip()
            port.dtr = False
            port.rts = False
            port.open()
            self.port = port
            self.connect_button.configure(text="Putuskan")
            self.pending_values.clear()
            self.pending_mask = None
            self.sync_values = True
            self.next_sync = monotonic() + 1
            self.status.set("USB terbuka · menunggu balasan simulator.")
            self.send({"type": "sim_get"})
        except (serial.SerialException, ValueError) as exc:
            self.status.set(str(exc))

    def disconnect(self, detail):
        if self.port is not None:
            self.port.close()
        self.port = None
        self.buffer.clear()
        self.pending_values.clear()
        self.pending_mask = None
        self.connect_button.configure(text="Hubungkan")
        self.profile_picker.configure(state="disabled")
        self.status.set(detail)

    def send(self, message):
        if self.port is None:
            return
        try:
            data = (json.dumps(message, separators=(",", ":"), allow_nan=False) + "\n").encode()
            if self.port.write(data) != len(data):
                self.disconnect("Pengiriman serial terpotong.")
        except (serial.SerialException, OSError) as exc:
            self.disconnect(str(exc))

    def restore_defaults(self):
        if self.port is not None:
            self.pending_values.clear()
            self.pending_mask = None
            self.sync_values = True
            self.next_sync = monotonic() + 1
            self.send({"type": "sim_reset"})

    def slider_changed(self, key, raw):
        _, label, decimals = self.sliders[key]
        value = round(float(raw), decimals) if decimals else round(float(raw))
        label.set(f"{value:.{decimals}f}")
        if not self.synchronizing:
            self.pending_values[key] = value

    def change_gear(self, value):
        self.pending_values.update(gear=value, gearPos=value)

    def change_profile(self, _event):
        index = self.profile_picker.current()
        if index >= 0 and self.port is not None:
            self.send({"type": "sim_profile", "index": index})

    def update_profiles(self, event):
        if "profiles" in event:
            self.profiles = event["profiles"]
            self.profile_picker.configure(values=[
                f"{item['connector']} · {item['model']}" for item in self.profiles
            ])
        if not self.profiles or "profileIndex" not in event:
            return
        index = event["profileIndex"]
        self.profile_picker.current(index)
        profile = self.profiles[index]
        identity = f"{profile['id']}  ·  {profile['part']}"
        if event["streaming"]:
            identity += "  ·  Stop Live untuk mengganti profil."
        elif event.get("infoRequired"):
            identity += "  ·  Jalankan Info ECU lagi di APK."
        self.profile_detail.set(identity)
        self.profile_picker.configure(state="disabled" if event["streaming"] else "readonly")

    def change_faults(self):
        self.pending_mask = sum(1 << index for index, flag in enumerate(self.faults) if flag.get())

    def receive(self, line):
        try:
            event = json.loads(line)
        except (UnicodeDecodeError, ValueError):
            return
        if not isinstance(event, dict) or event.get("type") != "sim_state":
            return
        link = "SPP terhubung" if event["connected"] else "menunggu APK FLASHPRO"
        live = "Live aktif" if event["streaming"] else "Standby"
        self.status.set(f"USB siap  ·  {link}  ·  {live}")
        self.update_profiles(event)
        if self.pending_mask is None:
            for index, flag in enumerate(self.faults):
                flag.set(bool(event["dtcMask"] & (1 << index)))
        if self.sync_values:
            self.synchronizing = True
            try:
                values = event["values"]
                for key, (slider, label, decimals) in self.sliders.items():
                    slider.set(values[key])
                    label.set(f"{values[key]:.{decimals}f}")
                self.gear.set(values["gearPos"])
                for key, variable in self.switches.items():
                    variable.set(values[key])
            finally:
                self.synchronizing = False
            self.sync_values = False

    def poll(self):
        if self.port is not None:
            try:
                self.buffer.extend(self.port.read(min(4096, self.port.in_waiting)))
                while b"\n" in self.buffer:
                    line, _, rest = self.buffer.partition(b"\n")
                    self.buffer = bytearray(rest)
                    self.receive(line)
                if len(self.buffer) > 4096:
                    self.buffer.clear()
                if self.sync_values and monotonic() >= self.next_sync:
                    self.next_sync = monotonic() + 1
                    self.send({"type": "sim_get"})
                if not self.sync_values and (self.pending_values or self.pending_mask is not None):
                    packet = {"type": "sim_set", "values": self.pending_values}
                    if self.pending_mask is not None:
                        packet["dtcMask"] = self.pending_mask
                    self.send(packet)
                    self.pending_values = {}
                    self.pending_mask = None
            except (serial.SerialException, OSError) as exc:
                self.disconnect(str(exc))
        self.root.after(60, self.poll)

    def close(self):
        self.disconnect("")
        self.root.destroy()


if __name__ == "__main__":
    app = tk.Tk()
    Panel(app)
    app.mainloop()
