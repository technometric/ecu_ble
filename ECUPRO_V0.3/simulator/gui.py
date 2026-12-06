"""ECUPRO ECU Simulator S04 - dynamic desktop GUI.
Profile selects ECM ID / label. Diagnostic table selects the decoder family.
Compatible with the existing simulator firmware command set:
  CLEAR
  FRAME <HEX>
"""
import json
import queue
import threading
import time
import math
from tkinter import filedialog
import pathlib
import tkinter as tk
from tkinter import ttk, messagebox

ROOT = pathlib.Path(__file__).resolve().parent
PROFILE_FILE_CANDIDATES = [
    ROOT / "ecu_profiles.json",
    ROOT.parent / "ecu_profiles.json",
]
for _p in PROFILE_FILE_CANDIDATES:
    if _p.exists():
        PROFILE_FILE = _p
        break
else:
    raise FileNotFoundError("ecu_profiles.json not found")

PROFILES = json.loads(PROFILE_FILE.read_text())

# Schema inherited from previous simulator / current decoder assumptions.
COMMON = [
    ("RPM", 4, 2, 1, 0, 1500),
    ("TPS Volt", 6, 1, 5 / 256, 0, 0.46875),
    ("TPS deg", 7, 1, 0.5, 0, 0),
]
ECT = [
    ("ECT Volt", 8, 1, 5 / 256, 0, 1.71875),
    ("ECT C", 9, 1, 1, -40, 50),
]
AIR = [
    ("IAT Volt", 10, 1, 5 / 256, 0, 2),
    ("IAT C", 11, 1, 1, -40, 30),
    ("MAP Volt", 12, 1, 5 / 256, 0, 1),
    ("MAP raw", 13, 1, 1, 0, 32),
]
SCHEMA = {}
for t in (0x10, 0x11, 0x13, 0x17):
    fields = COMMON + ECT + (AIR if t != 0x17 else [])
    if t in (0x10, 0x11):
        fields += [
            ("Battery V", 16, 1, 0.1, 0, 14.4),
            ("Speed", 17, 1, 1, 0, 0),
            ("INJ decoder ms", 18, 1, 1 / 200, 0, 0.01),
            ("IGN deg", 20, 1, 0.5, -64, 14),
        ]
    else:
        fields += [
            ("Battery V", 14, 1, 0.1, 0, 14.4),
            ("INJ decoder ms", 15, 1, 1 / (400 if t == 0x13 else 200), 0, 0.01),
            ("IGN deg", 17, 1, 0.5, -64, 14),
        ]
    if t == 0x17:
        fields += [
            ("Mode raw", 18, 1, 1, 0, 0),
            ("Speed", 19, 1, 1, 0, 0),
        ]
    SCHEMA[t] = fields
SCHEMA[0x16] = [COMMON[0]] + [
    (name, idx, 1, scale, off, default)
    for name, idx, scale, off, default in [
        ("AP1 Volt", 6, 5 / 256, 0, 0.5),
        ("AP2 Volt", 7, 5 / 256, 0, 0.5),
        ("AP1 deg", 8, 0.5, 0, 0),
        ("AP2 deg", 9, 0.5, 0, 0),
        ("TP1 Volt", 10, 5 / 256, 0, 0.5),
        ("TP2 Volt", 11, 5 / 256, 0, 0.5),
        ("TP1 deg", 12, 0.5, 0, 0),
        ("TP2 deg", 13, 0.5, 0, 0),
        ("ECT Volt", 15, 5 / 256, 0, 1.71875),
        ("ECT C", 16, 1, -40, 50),
        ("IAT Volt", 17, 5 / 256, 0, 2),
        ("IAT C", 18, 1, -40, 30),
        ("MAP Volt", 19, 5 / 256, 0, 1),
        ("MAP raw", 20, 1, 0, 32),
        ("Battery V", 23, 0.1, 0, 14.4),
        ("Speed", 24, 1, 0, 0),
        ("INJ decoder ms", 25, 1 / 200, 0, 0.01),
        ("IGN deg", 26, 0.5, -64, 14),
    ]
]
LENGTH = {0x10: 24, 0x11: 24, 0x13: 24, 0x16: 28, 0x17: 24}

FIELD_META = {
    "RPM": (0, 12000, 50),
    "TPS Volt": (0, 5, 0.01953),
    "TPS deg": (0, 90, 0.5),
    "ECT Volt": (0, 5, 0.01953),
    "ECT C": (-30, 130, 1),
    "IAT Volt": (0, 5, 0.01953),
    "IAT C": (-30, 120, 1),
    "MAP Volt": (0, 5, 0.01953),
    "MAP raw": (0, 255, 1),
    "Battery V": (8, 18, 0.1),
    "Speed": (0, 240, 1),
    "INJ decoder ms": (0, 10, 0.005),
    "IGN deg": (-20, 80, 0.5),
    "Mode raw": (0, 255, 1),
    "AP1 Volt": (0, 5, 0.01953),
    "AP2 Volt": (0, 5, 0.01953),
    "AP1 deg": (0, 90, 0.5),
    "AP2 deg": (0, 90, 0.5),
    "TP1 Volt": (0, 5, 0.01953),
    "TP2 Volt": (0, 5, 0.01953),
    "TP1 deg": (0, 90, 0.5),
    "TP2 deg": (0, 90, 0.5),
}
AUX_META = {
    "O2 raw": (0, 255, 1, 51),
    "Trim raw": (0, 255, 1, 120),
    "Switch byte": (0, 255, 1, 0),
    "Pump byte": (0, 255, 1, 1),
    "Fan byte": (0, 255, 1, 0),
}


def frame(service, table, payload):
    b = bytearray([2, len(payload) + 5, service, table]) + bytearray(payload)
    b.append((-sum(b)) & 0xFF)
    return b


def primary(table, values):
    b = bytearray(LENGTH[table])
    b[:4] = bytes([2, len(b), 0x71, table])
    for name, idx, n, scale, offset, default in SCHEMA[table]:
        raw = round((float(values.get(name, default)) - offset) / scale)
        if not (0 <= raw < 256**n):
            raise ValueError(f"{name}: out of range")
        b[idx : idx + n] = raw.to_bytes(n, "big")
    if table == 0x17:
        b[12:14] = b"\xff\xff"  # keep fallback exercise behavior
    b[-1] = (-sum(b[:-1])) & 0xFF
    return b


def packets(ecmid, table, values, o2, trim, switch, pump, fan, dtc_pairs):
    out = [
        frame(0x71, 0, bytes.fromhex(ecmid) + bytes(5)),
        primary(table, values),
        frame(0x71, 0x20, [o2, trim, 0]),
        frame(0x71, 0xD1, [switch, 0, 0, 0, pump, fan]),
    ]
    if table == 0x13:
        out.pop(2)  # no O2 table for this synthetic layout
    for service, count in [(0x73, 2), (0x74, 3)]:
        for page in range(1, count + 1):
            codes = dtc_pairs if service == 0x74 and page == 1 else []
            payload = [0] + [v for pair in codes for v in pair]
            payload += [0] * (7 - len(payload))
            out.append(frame(service, page, payload))
    return out


KNOWN={'0101A10F01':'17','0101AE0F01':'17'}
BG='#101827'; PANEL='#1d2b3e'; FG='#e2e8f0'; MUTED='#a5b6cc'; ACC='#38bdf8'
OFF_SECONDS=12
class SpinField(ttk.Frame):
    def __init__(self, master, name, lo, hi, step, default, callback, slider=False):
        super().__init__(master, padding=12, style="Card.TFrame")
        self.var=tk.StringVar(value=str(default)); self.lo=lo; self.hi=hi; self.step=step; self.callback=callback
        self.columnconfigure(0,weight=1)
        ttk.Label(self,text=name,style='Card.TLabel').grid(row=0,column=0,sticky='w')
        self.spin=ttk.Spinbox(self,from_=lo,to=hi,increment=step,textvariable=self.var,width=12,justify='right',format='%.5f' if step<1 else '%.0f',command=self.changed)
        self.spin.grid(row=0,column=1,sticky='e'); self.spin.bind('<Return>',self.changed); self.spin.bind('<FocusOut>',self.changed)
        self.scale=None
        if slider:
            self.scale=ttk.Scale(self,from_=lo,to=hi,command=self.slide,style='Bench.Horizontal.TScale'); self.scale.set(default); self.scale.grid(row=1,column=0,columnspan=2,sticky='ew',pady=(9,0))
    def get(self): return self.var.get()
    def set(self,v):
        v=float(v)
        if not math.isfinite(v) or not self.lo-1e-8<=v<=self.hi+1e-8: raise ValueError('Value outside input range')
        if self.scale:self.scale.set(v)
        self.var.set(f'{v:.5f}' if self.step<1 else str(round(v)))
    def slide(self,v):
        x=min(self.hi,max(self.lo,round(float(v)/self.step)*self.step)); self.var.set(f'{x:.5f}' if self.step<1 else str(round(x))); self.callback()
    def changed(self,*_):
        try:self.set(self.get()); self.callback()
        except ValueError:pass

class App:
    def __init__(self,root):
        self.root=root; root.title('ECUPRO | ECU Simulator S04'); root.geometry('1040x740'); root.minsize(820,620)
        self.serial=None; self.active=None; self.busy=False; self.pending=False; self.timer=None; self.ready_at=0; self.results=queue.Queue(); self.fields={}; self.aux={}; self.profile_indices=[]; self.last_payload=None
        self.status=tk.StringVar(value='USB disconnected'); self.identity=tk.StringVar(value='No profile applied'); self.hint=tk.StringVar(); self.auto=tk.BooleanVar(value=True); self.search=tk.StringVar(); self.port=tk.StringVar(value='/dev/ttyUSB0'); self.dtc=tk.StringVar(value=''); self.raw_switch=tk.StringVar(value='0'); self.raw_mode=tk.BooleanVar(value=False)
        self.build(); self.filter_profiles(); idx=next((i for i,p in enumerate(PROFILES) if p['ecmId']=='0101AE0F01'),0); self.profile.current(idx); self.profile_changed(); self.refresh_ports(); self.root.after(50,self.poll); self.root.protocol('WM_DELETE_WINDOW',self.close)
    def build(self):
        r=self.root; r.configure(bg=BG); r.columnconfigure(0,weight=1); r.rowconfigure(3,weight=1)
        st=ttk.Style(r); st.theme_use('clam'); st.configure('.',background=BG,foreground=FG,font=('DejaVu Sans',10)); st.configure('TFrame',background=BG); st.configure('TLabel',background=BG,foreground=FG); st.configure('Muted.TLabel',foreground=MUTED); st.configure('Title.TLabel',font=('DejaVu Sans',19,'bold'),foreground=ACC); st.configure('TButton',padding=7,background=PANEL,foreground=FG); st.map('TButton',background=[('active','#334155')]); st.configure('Accent.TButton',background='#0369a1',foreground='white'); st.configure('TEntry',fieldbackground=PANEL,foreground=FG,insertcolor=FG); st.configure('TCombobox',fieldbackground=PANEL,foreground=FG,arrowcolor=FG); st.map('TCombobox',fieldbackground=[('readonly',PANEL)],foreground=[('readonly',FG)]); st.configure('TSpinbox',fieldbackground=PANEL,foreground=FG,arrowcolor=FG,insertcolor=FG); st.configure('TNotebook',background=BG,borderwidth=0); st.configure('TNotebook.Tab',padding=(16,8),background=PANEL); st.map('TNotebook.Tab',background=[('selected','#075985')]); st.configure('TCheckbutton',background=BG,foreground=FG); st.configure('TLabelframe',background=BG,foreground=FG); st.configure('TLabelframe.Label',background=BG,foreground=ACC); r.option_add('*TCombobox*Listbox.background',PANEL); r.option_add('*TCombobox*Listbox.foreground',FG)
        st.configure('Card.TFrame',background=PANEL); st.configure('Card.TLabel',background=PANEL,foreground=FG,font=('DejaVu Sans',10,'bold')); st.configure('Bench.Horizontal.TScale',background=ACC,troughcolor='#34445a',bordercolor=PANEL,lightcolor=ACC,darkcolor=ACC); st.configure('TSpinbox',bordercolor='#41536c',lightcolor=PANEL,darkcolor=PANEL); st.configure('TButton',bordercolor='#34445a',lightcolor=PANEL,darkcolor=PANEL); st.configure('TLabelframe',bordercolor='#34445a',lightcolor=BG,darkcolor=BG); st.configure('TNotebook',bordercolor='#34445a',lightcolor=BG,darkcolor=BG)
        top=ttk.Frame(r,padding=(16,12)); top.grid(row=0,column=0,sticky='ew'); top.columnconfigure(0,weight=1)
        ttk.Label(top,text='ECUPRO  /  ECU SIMULATOR',style='Title.TLabel').grid(row=0,column=0,sticky='w'); ttk.Label(top,text='S04   •   UART bench lab',style='Muted.TLabel').grid(row=1,column=0,sticky='w')
        usb=ttk.Frame(top); usb.grid(row=0,column=1,rowspan=2,sticky='e'); self.ports=ttk.Combobox(usb,textvariable=self.port,width=19); self.ports.pack(side='left'); ttk.Button(usb,text='Refresh',command=self.refresh_ports).pack(side='left',padx=4); self.connect_btn=ttk.Button(usb,text='Connect USB',command=self.connect); self.connect_btn.pack(side='left'); ttk.Label(usb,textvariable=self.status,style='Muted.TLabel').pack(side='left',padx=8)
        sel=ttk.LabelFrame(r,text='01   Virtual ECU',padding=12); sel.grid(row=1,column=0,sticky='ew',padx=16,pady=4); sel.columnconfigure(1,weight=1)
        ttk.Label(sel,text='Search model / ECM ID').grid(row=0,column=0,sticky='w',padx=(0,12)); ttk.Entry(sel,textvariable=self.search).grid(row=0,column=1,sticky='ew'); self.search.trace_add('write',lambda *_:self.filter_profiles()); ttk.Label(sel,text='Profile').grid(row=1,column=0,sticky='w',pady=6); self.profile=ttk.Combobox(sel,state='readonly'); self.profile.grid(row=1,column=1,sticky='ew',pady=6); self.profile.bind('<<ComboboxSelected>>',self.profile_changed)
        ttk.Label(sel,text='Diagnostic table').grid(row=2,column=0,sticky='w'); row=ttk.Frame(sel); row.grid(row=2,column=1,sticky='ew'); self.table=ttk.Combobox(row,state='readonly',values=['10','11','13','16','17'],width=7); self.table.set('17'); self.table.pack(side='left'); self.table.bind('<<ComboboxSelected>>',self.table_changed); ttk.Label(row,textvariable=self.hint,style='Muted.TLabel').pack(side='left',padx=12)
        act=ttk.Frame(r,padding=(16,6)); act.grid(row=2,column=0,sticky='ew'); self.apply_btn=ttk.Button(act,text='Apply ECU / Restart',style='Accent.TButton',command=lambda:self.apply(True)); self.apply_btn.pack(side='left'); self.update_btn=ttk.Button(act,text='Send values',command=lambda:self.apply(False)); self.update_btn.pack(side='left',padx=5); ttk.Checkbutton(act,text='Auto update',variable=self.auto,command=self.changed).pack(side='left',padx=8); ttk.Label(act,textvariable=self.identity,style='Muted.TLabel').pack(side='left',padx=8)
        nb=ttk.Notebook(r); nb.grid(row=3,column=0,sticky='nsew',padx=16,pady=4); self.engine=ttk.Frame(nb,padding=10); self.sensors=ttk.Frame(nb,padding=10); self.switches=ttk.Frame(nb,padding=10); self.faults=ttk.Frame(nb,padding=10); self.tools=ttk.Frame(nb,padding=10)
        for page,name in [(self.engine,'Engine'),(self.sensors,'Sensors'),(self.switches,'O2 / Switches'),(self.faults,'DTC'),(self.tools,'Presets / Log')]:nb.add(page,text=name)
        self.engine_fields=ttk.Frame(self.engine); self.engine_fields.pack(fill='both',expand=True); self.sensor_fields=ttk.Frame(self.sensors); self.sensor_fields.pack(fill='both',expand=True)
        self.build_switches(); ttk.Label(self.faults,text='Synthetic DTC pairs — maximum 3 (example: 7-1,8-2)').pack(anchor='w'); ent=ttk.Entry(self.faults,textvariable=self.dtc,width=40); ent.pack(anchor='w',pady=10); self.dtc.trace_add('write',lambda *_:self.changed()); ttk.Button(self.faults,text='Clear simulated DTC',command=lambda:self.dtc.set('')).pack(anchor='w'); ttk.Label(self.faults,text='Injected into simulator service 0x74 page 1; no real ECU reset.',style='Muted.TLabel').pack(anchor='w',pady=12)
        pre=ttk.Frame(self.tools); pre.pack(fill='x');
        for name in ('Idle','Warm','Rev'):ttk.Button(pre,text=name,command=lambda n=name:self.preset(n)).pack(side='left',padx=3)
        ttk.Button(pre,text='Save preset',command=self.save).pack(side='left',padx=8); ttk.Button(pre,text='Load preset',command=self.load).pack(side='left'); ttk.Button(pre,text='Clear log',command=lambda:self.log.delete('1.0','end')).pack(side='right'); self.log=tk.Text(self.tools,bg=PANEL,fg=FG,insertbackground=FG,font=('DejaVu Sans Mono',9),height=12,wrap='none'); self.log.pack(fill='both',expand=True,pady=10)
        ttk.Label(r,text='Synthetic bench only  •  Table mapping for unverified models is manual  •  UART 3.3 V',style='Muted.TLabel',padding=(16,6)).grid(row=4,column=0,sticky='w')
    def refresh_ports(self):
        try:
            from serial.tools import list_ports
            self.ports['values']=[p.device for p in list_ports.comports()]
        except ImportError:pass
    def filter_profiles(self):
        old=self.profile.get(); q=self.search.get().casefold(); self.profile_indices=[i for i,p in enumerate(PROFILES) if q in (p['ecmId']+' '+p['profile']).casefold()]; vals=[f'{PROFILES[i]["ecmId"]} | {PROFILES[i]["profile"]}' for i in self.profile_indices]; self.profile['values']=vals
        if old in vals:self.profile.set(old)
        else:self.profile.set(''); self.identity.set('Select a profile, then Apply ECU')
    def selected(self):
        i=self.profile.current()
        if i<0:raise ValueError('Select an ECU profile')
        return PROFILES[self.profile_indices[i]]
    def profile_changed(self,*_):
        p=self.selected(); known=KNOWN.get(p['ecmId']); self.hint.set('Verified on bench: 0x17' if known else 'Unverified — select table manually')
        if known:self.table.set(known)
        self.reload(); self.identity.set('Profile selected — Apply ECU')
    def table_changed(self,*_):
        self.reload(); self.identity.set('Table changed — Apply ECU')
    def reload(self):
        for parent in (self.engine_fields,self.sensor_fields):
            for w in parent.winfo_children():w.destroy()
            for c in range(2):parent.columnconfigure(c,weight=1)
        self.fields={}; t=int(self.table.get(),16); counts=[0,0]; primary_names={'RPM','TPS Volt','TPS deg','ECT Volt','ECT C','Battery V','Speed','INJ decoder ms','IGN deg','Mode raw'}
        for name,idx,n,scale,off,default in SCHEMA[t]:
            group=0 if name in primary_names else 1; parent=(self.engine_fields,self.sensor_fields)[group]; i=counts[group]; counts[group]+=1
            lo,hi,step=FIELD_META.get(name,(0,255,1)); lo=max(lo,off); hi=min(hi,(256**n-1)*scale+off); step=scale if name.endswith('Volt') or name=='INJ decoder ms' else step
            w=SpinField(parent,name,lo,hi,step,default,self.changed,name in {'RPM','TPS deg','ECT C','Battery V','AP1 deg','TP1 deg'}); w.grid(row=i//2,column=i%2,sticky='ew',padx=5,pady=3); self.fields[name]=w
        if not counts[1]:ttk.Label(self.sensor_fields,text='No extra intake sensors in this decoder schema.',style='Muted.TLabel').grid(row=0,column=0,sticky='w')
        for w in (self.aux['O2 raw'],self.aux['Trim raw']):
            if t==0x13:w.grid_remove()
            else:w.grid()
        self.oxygen_note.set('O2 table omitted for Table 13 (synthetic layout)' if t==0x13 else 'O2 and AFR are calculated from the two raw bytes')
        self.changed()
        if t==0x13:self.o2preview.set('No O2 data in this synthetic table')
    def build_switches(self):
        self.oxygen_note=tk.StringVar(); ttk.Label(self.switches,textvariable=self.oxygen_note,style='Muted.TLabel').grid(row=0,column=0,columnspan=2,sticky='w'); self.switches.columnconfigure(0,weight=1); self.switches.columnconfigure(1,weight=1)
        for i,(name,default) in enumerate([('O2 raw',51),('Trim raw',120)]):
            w=SpinField(self.switches,name,0,255,1,default,self.changed,True); w.grid(row=1,column=i,sticky='ew'); self.aux[name]=w
        self.o2preview=tk.StringVar(); ttk.Label(self.switches,textvariable=self.o2preview).grid(row=2,column=0,columnspan=2,sticky='w',pady=8)
        self.high=tk.StringVar(value='Normal'); self.low=tk.StringVar(value='OnGear'); self.pump=tk.BooleanVar(value=True); self.fan=tk.BooleanVar(value=False)
        ttk.Label(self.switches,text='Bank / side stand (shared nibble)').grid(row=3,column=0,sticky='w'); cb=ttk.Combobox(self.switches,textvariable=self.high,values=['Normal','Bank Angle ON','Side Stand ON'],state='readonly'); cb.grid(row=3,column=1,sticky='ew'); cb.bind('<<ComboboxSelected>>',self.changed)
        ttk.Label(self.switches,text='Starter / gear (shared nibble)').grid(row=4,column=0,sticky='w'); cb=ttk.Combobox(self.switches,textvariable=self.low,values=['OnGear','Neutral','Starter ON'],state='readonly'); cb.grid(row=4,column=1,sticky='ew'); cb.bind('<<ComboboxSelected>>',self.changed)
        ttk.Checkbutton(self.switches,text='Fuel pump ON',variable=self.pump,command=self.changed).grid(row=5,column=0,sticky='w',pady=8); ttk.Checkbutton(self.switches,text='Fan ON',variable=self.fan,command=self.changed).grid(row=5,column=1,sticky='w'); ttk.Checkbutton(self.switches,text='Raw switch override (0–255)',variable=self.raw_mode,command=self.changed).grid(row=6,column=0,sticky='w'); ttk.Spinbox(self.switches,from_=0,to=255,increment=1,textvariable=self.raw_switch,format='%.0f',command=self.changed).grid(row=6,column=1,sticky='ew'); self.raw_switch.trace_add('write',lambda *_:self.changed()); ttk.Label(self.switches,text='Switch controls follow the current ECUPRO D1 decoder, not independent physical switches.',style='Muted.TLabel').grid(row=7,column=0,columnspan=2,sticky='w',pady=10)
    def changed(self,*_):
        try:
            a=int(float(self.aux['O2 raw'].get())); b=int(float(self.aux['Trim raw'].get())); self.o2preview.set(f'O2 voltage {a/195.195:.4f} V   |   Fuel trim {b/128.257:.4f}   |   AFR est. {b/128.257*14.76:.4f}')
        except (ValueError,KeyError,AttributeError):pass
        if self.table.get()=='13' and hasattr(self,'o2preview'):self.o2preview.set('No O2 data in this synthetic table')
        if self.timer:self.root.after_cancel(self.timer); self.timer=None
        if self.auto.get() and self.active and self.serial:self.timer=self.root.after(180,self.auto_send)
    def auto_send(self):
        self.timer=None
        try:
            if not self.auto.get() or self.active!=(self.selected()['ecmId'],int(self.table.get(),16)):return
        except ValueError:return
        if self.busy:self.pending=True;return
        self.apply(False,quiet=True)
    def snapshot(self):
        p=self.selected(); t=int(self.table.get(),16); values={k:float(w.get()) for k,w in self.fields.items()}; a=[int(float(self.aux[k].get())) for k in ('O2 raw','Trim raw')]; switch=int(float(self.raw_switch.get())) if self.raw_mode.get() else (['Normal','Bank Angle ON','Side Stand ON'].index(self.high.get())<<4)|['OnGear','Neutral','Starter ON'].index(self.low.get()); codes=[tuple(map(int,x.strip().split('-'))) for x in self.dtc.get().split(',') if x.strip()]
        if len(codes)>3 or any(len(c)!=2 or not all(0<=v<=255 for v in c) for c in codes):raise ValueError('Invalid DTC pairs')
        if any(not math.isfinite(v) for v in values.values()):raise ValueError('Non-finite sensor value')
        return (p['ecmId'],t),packets(p['ecmId'],t,values,*a,switch,int(self.pump.get()),int(self.fan.get()),codes)
    def connect(self):
        if self.busy:return
        if self.serial:self.serial.close(); self.serial=None; self.active=None; self.last_payload=None; self.connect_btn.configure(text='Connect USB'); self.status.set('USB disconnected'); self.identity.set('No profile applied'); return
        try:
            import serial
            self.serial=serial.Serial(self.port.get(),115200,timeout=.25,write_timeout=1); self.ready_at=time.monotonic()+1.8; self.active=None; self.last_payload=None; self.connect_btn.configure(text='Disconnect'); self.status.set('USB connected'); self.append('USB connected — Apply ECU after board boots')
        except Exception as e:messagebox.showerror('USB',str(e))
    def apply(self,reset,quiet=False):
        if self.busy:
            if quiet:self.pending=True
            return
        try:
            if not self.serial:raise ValueError('Connect USB first')
            ident,frames=self.snapshot()
            if not reset and ident!=self.active:raise ValueError('Apply ECU first after changing model/table')
            payload=tuple(bytes(f) for f in frames)
            if not reset and payload==self.last_payload:return
            # Update only changed frames. Preserve S01 protocol and frame boundaries.
            changed_frames=payload if reset or not self.last_payload else tuple(f for f in payload if f not in self.last_payload)
            cmds=(['OFF','CLEAR'] if reset else [])+['FRAME '+f.hex().upper() for f in changed_frames]+(['ON'] if reset else [])
            self.busy=True; self.apply_btn.state(['disabled']); self.update_btn.state(['disabled']); self.connect_btn.state(['disabled']); self.status.set('ECU OFF / loading' if reset else 'Sending…'); threading.Thread(target=self.worker,args=(self.serial,ident,payload,cmds,reset),daemon=True).start()
        except Exception as e:
            self.status.set(str(e))
            if not quiet:messagebox.showerror('Simulator',str(e))
    def worker(self,ser,ident,payload,cmds,reset):
        logs=[]
        try:
            time.sleep(max(0,self.ready_at-time.monotonic())); ser.reset_input_buffer()
            offline_since=None
            for cmd in cmds:
                if cmd=='ON' and offline_since is not None:
                    time.sleep(max(0,OFF_SECONDS-(time.monotonic()-offline_since)))
                ser.write((cmd+'\n').encode()); end=time.monotonic()+3; ack=''
                while time.monotonic()<end:
                    line=ser.readline().decode(errors='replace').strip()
                    if line.startswith(('OK ','ERR ')):ack=line;break
                expected='OK '+(cmd if cmd in ('OFF','ON','CLEAR') else 'FRAME')
                if ack!=expected:raise IOError(f'{cmd[:16]}: {ack or "ACK timeout"}')
                if cmd=='OFF':offline_since=time.monotonic()
                logs.append(cmd+' -> '+ack)
            self.results.put((ident,payload,logs,None,reset))
        except Exception as e:self.results.put((ident,payload,logs,str(e),reset))
    def poll(self):
        try:
            while True:
                ident,payload,logs,err,reset=self.results.get_nowait(); self.busy=False; self.apply_btn.state(['!disabled']); self.update_btn.state(['!disabled']); self.connect_btn.state(['!disabled']);
                for line in logs:self.append(line)
                if err:self.active=None; self.last_payload=None; self.status.set('Send failed — Apply ECU again'); self.append('ERROR: '+err)
                else:
                    self.active=ident; self.last_payload=payload; self.status.set('USB ready'); self.identity.set(f'Active: {ident[0]} / T{ident[1]:02X}');
                    if reset:self.append('ECU ON after 12 s OFF. Scanner should auto-detect; if not, retry AUTO in APK.')
                if self.pending:self.pending=False; self.changed()
        except queue.Empty:pass
        self.root.after(50,self.poll)
    def preset(self,name):
        vals={'Idle':{'RPM':1500,'ECT C':55,'ECT Volt':1.71875,'TPS deg':0,'TPS Volt':.46875,'Battery V':14.2,'Speed':0},'Warm':{'RPM':1450,'ECT C':78,'ECT Volt':.83984,'TPS deg':0,'TPS Volt':.44922,'Battery V':14.4},'Rev':{'RPM':4500,'TPS deg':15,'TPS Volt':1.2,'IGN deg':28,'Battery V':14.1,'Speed':20}}[name]
        for k,v in vals.items():
            if k in self.fields:self.fields[k].set(v)
        self.changed()
    def save(self):
        try:
            ident,_=self.snapshot(); data={'ecmId':ident[0],'table':f'{ident[1]:02X}','values':{k:w.get() for k,w in self.fields.items()},'aux':{k:w.get() for k,w in self.aux.items()},'high':self.high.get(),'low':self.low.get(),'pump':self.pump.get(),'fan':self.fan.get(),'raw_mode':self.raw_mode.get(),'raw_switch':self.raw_switch.get(),'dtc':self.dtc.get()}; path=filedialog.asksaveasfilename(defaultextension='.json',filetypes=[('JSON','*.json')]);
            if path:pathlib.Path(path).write_text(json.dumps(data,indent=2)); self.append('Saved '+path)
        except Exception as e:messagebox.showerror('Preset',str(e))
    def load(self):
        try:
            path=filedialog.askopenfilename(filetypes=[('JSON','*.json')]);
            if not path:return
            d=json.loads(pathlib.Path(path).read_text()); self.search.set(''); idx=next(i for i,p in enumerate(PROFILES) if p['ecmId']==d['ecmId']); self.profile.current(idx); self.profile_changed(); self.table.set(d['table']); self.reload();
            for k,v in d['values'].items():
                if k in self.fields:self.fields[k].set(v)
            for k,v in d['aux'].items():self.aux[k].set(v)
            for k in ('high','low','pump','fan','raw_mode','raw_switch','dtc'):getattr(self,k).set(d[k])
            self.identity.set('Preset loaded — Apply ECU'); self.changed()
        except Exception as e:messagebox.showerror('Preset',str(e))
    def append(self,s):
        self.log.insert('end',s+'\n'); self.log.see('end')
        if int(self.log.index('end-1c').split('.')[0])>1500:self.log.delete('1.0','300.0')
    def close(self):
        if self.serial:self.serial.close()
        self.root.destroy()
if __name__=='__main__':
    root=tk.Tk(); App(root); root.mainloop()
