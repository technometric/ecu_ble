"""Synthetic ECU generator. Table selection is independent of ECM ID intentionally."""
import json, pathlib, tkinter as tk
from tkinter import ttk, messagebox
PROFILES=json.loads((pathlib.Path(__file__).resolve().parent.parent/'ecu_profiles.json').read_text())
# Absolute frame offsets from existing ECUPRO decoder, not independently verified for all ECUs.
COMMON=[('RPM',4,2,1,0,1500),('TPS Volt',6,1,5/256,0,.46875),('TPS deg',7,1,.5,0,0)]
ECT=[('ECT Volt',8,1,5/256,0,1.71875),('ECT C',9,1,1,-40,50)]
AIR=[('IAT Volt',10,1,5/256,0,2),('IAT C',11,1,1,-40,30),('MAP Volt',12,1,5/256,0,1),('MAP raw',13,1,1,0,32)]
SCHEMA={}
for t in (0x10,0x11,0x13,0x17):
    fields=COMMON+ECT+(AIR if t!=0x17 else [])
    if t in (0x10,0x11): fields += [('Battery V',16,1,.1,0,14.4),('Speed',17,1,1,0,0),('INJ decoder ms',18,1,1/200,0,.01),('IGN deg',20,1,.5,-64,14)]
    else: fields += [('Battery V',14,1,.1,0,14.4),('INJ decoder ms',15,1,1/(400 if t==0x13 else 200),0,.01),('IGN deg',17,1,.5,-64,14)]
    if t==0x17:fields += [('Mode raw',18,1,1,0,0),('Speed',19,1,1,0,0)]
    SCHEMA[t]=fields
SCHEMA[0x16]=[COMMON[0]]+[(name,idx,1,scale,off,default) for name,idx,scale,off,default in [('AP1 Volt',6,5/256,0,.5),('AP2 Volt',7,5/256,0,.5),('AP1 deg',8,.5,0,0),('AP2 deg',9,.5,0,0),('TP1 Volt',10,5/256,0,.5),('TP2 Volt',11,5/256,0,.5),('TP1 deg',12,.5,0,0),('TP2 deg',13,.5,0,0),('ECT Volt',15,5/256,0,1.71875),('ECT C',16,1,-40,50),('IAT Volt',17,5/256,0,2),('IAT C',18,1,-40,30),('MAP Volt',19,5/256,0,1),('MAP raw',20,1,0,32),('Battery V',23,.1,0,14.4),('Speed',24,1,0,0),('INJ decoder ms',25,1/200,0,.01),('IGN deg',26,.5,-64,14)]]
LENGTH={0x10:24,0x11:24,0x13:24,0x16:28,0x17:24}
def frame(s,t,payload):
    b=bytearray([2,len(payload)+5,s,t])+bytearray(payload);b.append(-sum(b)&255);return b

def primary(t,values):
    b=bytearray(LENGTH[t]);b[:4]=bytes([2,len(b),0x71,t])
    for name,i,n,scale,offset,default in SCHEMA[t]:
        raw=round((float(values.get(name,default))-offset)/scale)
        if not 0<=raw<256**n:raise ValueError(f'{name}: out of range')
        b[i:i+n]=raw.to_bytes(n,'big')
    if t==0x17:b[12:14]=b'\xff\xff' # exercise fallback
    b[-1]=-sum(b[:-1])&255;return b

def packets(ecmid,t,values,o2,trim,switch,pump,fan,dtc):
    out=[frame(0x71,0,bytes.fromhex(ecmid)+bytes(5)),primary(t,values),frame(0x71,0x20,[o2,trim,0]),frame(0x71,0xd1,[switch,0,0,0,pump,fan])]
    for service,count in [(0x73,2),(0x74,3)]:
        for page in range(1,count+1):
            codes=dtc if service==0x74 and page==1 else []
            payload=[0]+[v for pair in codes for v in pair];payload += [0]*(7-len(payload));out.append(frame(service,page,payload))
    return out

class GUI:
    def __init__(self,root):
        self.root=root;root.title('ECUPRO ECU Simulator S01 — synthetic bench');self.serial=None
        top=ttk.Frame(root,padding=10);top.pack(fill='x')
        self.port=tk.StringVar(value='/dev/ttyUSB1');ttk.Entry(top,textvariable=self.port,width=22).pack(side='left');ttk.Button(top,text='Connect USB',command=self.connect).pack(side='left')
        self.profile=ttk.Combobox(root,state='readonly',width=65,values=[f'{p["ecmId"]} | {p["profile"]}' for p in PROFILES]);self.profile.pack(fill='x',padx=10);self.profile.current(next(i for i,p in enumerate(PROFILES) if p['ecmId']=='0101AE0F01'))
        self.table=ttk.Combobox(root,state='readonly',values=['10','11','13','16','17']);self.table.set('17');self.table.pack();self.table.bind('<<ComboboxSelected>>',lambda e:self.fields())
        self.body=ttk.Frame(root,padding=8);self.body.pack(fill='both');self.fields()
        aux=ttk.Frame(root,padding=8);aux.pack(fill='x');self.aux={}
        for i,(name,default) in enumerate([('O2 raw',51),('Trim raw',120),('Switch byte',0),('Pump byte',1),('Fan byte',0),('DTC e.g. 7-1,8-2','7-1')]):
            ttk.Label(aux,text=name).grid(row=i//2,column=(i%2)*2);v=tk.StringVar(value=str(default));self.aux[name]=v;ttk.Entry(aux,textvariable=v,width=14).grid(row=i//2,column=(i%2)*2+1)
        ttk.Button(root,text='Apply profile (CLEAR + frames)',command=lambda:self.apply(True)).pack(fill='x',padx=10);ttk.Button(root,text='Update live values',command=lambda:self.apply(False)).pack(fill='x',padx=10)
        self.log=tk.Text(root,height=9,width=75);self.log.pack(fill='both',expand=True);self.last_profile=None
    def fields(self):
        for w in self.body.winfo_children():w.destroy()
        self.vars={}
        for i,(name,_,_,_,_,default) in enumerate(SCHEMA[int(self.table.get(),16)]):
            v=tk.StringVar(value=str(default));self.vars[name]=v;ttk.Label(self.body,text=name).grid(row=i//2,column=i%2*2,sticky='w');ttk.Entry(self.body,textvariable=v,width=12).grid(row=i//2,column=i%2*2+1)
    def connect(self):
        try:
            import serial
            if self.serial:self.serial.close()
            self.serial=serial.Serial(self.port.get(),115200,timeout=3);self.last_profile=None;self.root.after(1800,lambda:self.log.insert('end','USB ready; apply profile\n'))
        except Exception as e:messagebox.showerror('USB',str(e))
    def apply(self,reset):
        try:
            t=int(self.table.get(),16);id=PROFILES[self.profile.current()]['ecmId'];profile=(id,t)
            if not reset and self.last_profile!=profile:raise ValueError('Apply profile first, then reconnect scanner.')
            vals={k:v.get() for k,v in self.vars.items()};aux=[int(self.aux[k].get()) for k in ['O2 raw','Trim raw','Switch byte','Pump byte','Fan byte']];codes=[tuple(map(int,x.strip().split('-'))) for x in self.aux['DTC e.g. 7-1,8-2'].get().split(',') if x.strip()]
            if len(codes)>3 or any(len(x)!=2 or any(not 0<=v<=255 for v in x) for x in codes):raise ValueError('Maximum 3 DTC pairs, bytes 0–255')
            out=packets(id,t,vals,*aux,codes)
            if not self.serial:raise ValueError('Connect USB first')
            self.serial.reset_input_buffer()
            cmds=(['CLEAR'] if reset else [])+['FRAME '+b.hex().upper() for b in out]
            for cmd in cmds:
                self.serial.write((cmd+'\n').encode());ack=self.serial.readline().decode(errors='replace').strip()
                if not ack.startswith('OK '):raise ValueError('Simulator rejected: '+ack)
                self.log.insert('end',cmd+' -> '+ack+'\n')
            self.log.see('end');self.last_profile=profile
        except Exception as e:messagebox.showerror('Simulator',str(e))
if __name__=='__main__':
    root=tk.Tk();GUI(root);root.mainloop()
