#!/usr/bin/env python3
import asyncio, queue, threading, time, tkinter as tk
from pathlib import Path
from tkinter import ttk, filedialog, messagebox
import sys
sys.path.insert(0,str(Path(__file__).resolve().parent/'tools'))
from prepare import prepare
from transport import open_usb,probe,scan,run_ota

class App:
    def __init__(self,root):
        self.root=root;root.title('ECUPRO R09 • BLE OTA Bench');root.geometry('820x710');root.minsize(670,620)
        self.events=queue.Queue();self.busy=False;self.cancel=threading.Event();self.identity=None;self.devices=[];self.paths=None;self.controls=[];self.last_progress=0
        f=ttk.Frame(root,padding=18);f.pack(fill='both',expand=True);f.columnconfigure(1,weight=1)
        ttk.Label(f,text='ECUPRO / BLE OTA LAB',font=('TkDefaultFont',17,'bold')).grid(row=0,columnspan=3,sticky='w')
        ttk.Label(f,text='v0.9.0 → v0.9.1 • Scanner cadangan saja • Lepas ECU motor • USB tetap terpasang',wraplength=740).grid(row=1,columnspan=3,sticky='w',pady=(4,14))
        self.source=tk.StringVar();self.dest=tk.StringVar();self.keys=tk.StringVar(value=str(Path.home()/'.ecupro-r09-keys'));self.port=tk.StringVar(value='/dev/ttyACM0');self.device=tk.StringVar();self.info=tk.StringVar(value='Belum membaca scanner');self.status=tk.StringVar(value='IDLE');self.detail=tk.StringVar(value='0 / 0 byte')
        for row,label,var in [(2,'Project firmware R09',self.source),(3,'Folder candidate baru',self.dest),(4,'Folder key R09',self.keys)]:
            ttk.Label(f,text=label).grid(row=row,column=0,sticky='w',pady=4);e=ttk.Entry(f,textvariable=var);e.grid(row=row,column=1,sticky='ew',padx=6);self.controls.append(e)
            b=ttk.Button(f,text='Browse',command=lambda v=var,r=row:self.browse(v,r));b.grid(row=row,column=2,sticky='ew');self.controls.append(b)
        self.button(f,'PREPARE v0.9.1',self.prepare_candidate,5,1);self.button(f,'Open candidate',self.open_candidate,5,2)
        ttk.Separator(f).grid(row=6,columnspan=3,sticky='ew',pady=12)
        ttk.Label(f,text='USB port').grid(row=7,column=0,sticky='w');self.ports=ttk.Combobox(f,textvariable=self.port);self.ports.grid(row=7,column=1,sticky='ew',padx=6);self.controls.append(self.ports);self.button(f,'Refresh USB',self.refresh_ports,7,2)
        self.button(f,'READ USB',self.read,8,2);ttk.Label(f,textvariable=self.info,wraplength=520).grid(row=8,columnspan=2,sticky='w',pady=8)
        ttk.Label(f,text='BLE scanner').grid(row=9,column=0,sticky='w');self.ble=ttk.Combobox(f,textvariable=self.device,state='readonly');self.ble.grid(row=9,column=1,sticky='ew',padx=6);self.controls.append(self.ble);self.button(f,'SCAN BLE',self.scan_ble,9,2)
        self.button(f,'START OTA',self.start,10,1);self.cancel_btn=ttk.Button(f,text='Cancel transfer',command=self.cancel.set,state='disabled');self.cancel_btn.grid(row=10,column=2,sticky='ew',pady=10)
        self.result=ttk.Label(f,textvariable=self.status,font=('TkDefaultFont',14,'bold'));self.result.grid(row=11,columnspan=3,sticky='w')
        self.bar=ttk.Progressbar(f,maximum=100);self.bar.grid(row=12,columnspan=3,sticky='ew',pady=6);ttk.Label(f,textvariable=self.detail).grid(row=13,columnspan=3,sticky='w')
        self.log=tk.Text(f,height=12,wrap='word',state='disabled');self.log.grid(row=14,columnspan=3,sticky='nsew',pady=(8,0));f.rowconfigure(14,weight=1)
        root.protocol('WM_DELETE_WINDOW',self.close);root.after(100,self.pump);self.refresh_ports()
    def button(self,f,text,cmd,row,col):
        b=ttk.Button(f,text=text,command=cmd);b.grid(row=row,column=col,sticky='ew',padx=3,pady=4);self.controls.append(b)
    def browse(self,var,row):
        d=filedialog.askdirectory()
        if not d:return
        if row==3:d=str(Path(d)/'ECUPRO_FW_0.9.1_lab')
        var.set(d)
        if row==2 and not self.dest.get():self.dest.set(str(Path(d).parent/'ECUPRO_FW_0.9.1_lab'))
    def refresh_ports(self):
        try:
            from serial.tools.list_ports import comports
            self.ports['values']=[p.device for p in comports()]
        except ImportError:self.write('Install pyserial dahulu.')
    def write(self,line):
        self.log.configure(state='normal');self.log.insert('end',str(line)+'\n');self.log.see('end');self.log.configure(state='disabled')
    def emit(self,k,v):self.events.put((k,v))
    def progress(self,n,total,speed):
        now=time.monotonic()
        if now-self.last_progress>.12 or n==total:self.last_progress=now;self.emit('progress',(n,total,speed))
    def work(self,label,fn,kind):
        if self.busy:return
        self.busy=True;self.cancel.clear();self.status.set(label);self.result.configure(foreground='#51469b');self.bar['value']=0;self.detail.set('');self.last_progress=0
        for c in self.controls:c.configure(state='disabled')
        self.cancel_btn.configure(state='normal' if kind=='ota' else 'disabled')
        def worker():
            try:self.emit('done',(kind,fn()))
            except Exception as e:self.emit('error',(kind,str(e)))
        threading.Thread(target=worker,daemon=True).start()
    def prepare_candidate(self):
        if not all(v.get().strip() for v in (self.source,self.dest,self.keys)):messagebox.showerror('Konfigurasi','Pilih project, folder candidate dan key.');return
        s,d,k=(v.get() for v in (self.source,self.dest,self.keys));self.paths=None;self.work('BUILDING CANDIDATE…',lambda:prepare(s,d,k,lambda x:self.emit('log',x)),'prepare')
    def open_candidate(self):
        from transport import candidate
        d=filedialog.askdirectory(title='Pilih folder candidate yang sudah di-build')
        if not d:return
        p=Path(d);paths=(p/'.pio/build/esp32c3_ota_lab/firmware.bin',p/'candidate.json',p/'ota_public.der')
        try:candidate(*paths);self.paths=paths;self.write('Candidate signature valid: '+str(paths[0]))
        except Exception as e:self.paths=None;messagebox.showerror('Candidate invalid',str(e))
    def read(self):
        p=self.port.get();self.identity=None;self.info.set('Membaca USB…')
        def task():
            with open_usb(p) as s:return probe(s)
        self.work('READING USB…',task,'read')
    def scan_ble(self):
        self.devices=[];self.device.set('');self.work('SCANNING BLE…',lambda:asyncio.run(scan()),'scan')
    def start(self):
        if not self.identity or self.identity.fw!='0.9.0' or not self.identity.valid or not self.paths:messagebox.showerror('Belum siap','READ USB harus v0.9.0 / VALID dan candidate signed harus tersedia.');return
        idx=self.ble.current()
        if len(self.devices)!=1 or idx!=0:messagebox.showerror('BLE','Hanya satu scanner ECUPRO boleh aktif di sekitar PC. Scan ulang.');return
        if not messagebox.askyesno('Bench OTA','Pastikan scanner CADANGAN, ECU motor terlepas, USB stabil, backup R09 tersedia dan APK di HP ditutup.\n\nRollback otomatis belum dijamin. Lanjut?'):return
        p=self.port.get();dev=self.devices[idx][1];identity=self.identity;paths=self.paths
        self.work('TRANSFERRING…',lambda:asyncio.run(run_ota(p,dev,identity,*paths,lambda x:self.emit('log',x),self.progress,self.cancel.is_set)),'ota')
    def pump(self):
        try:
            while True:
                kind,val=self.events.get_nowait()
                if kind=='log':self.write(val)
                elif kind=='progress':
                    n,total,speed=val;self.bar['value']=100*n/total;self.detail.set(f'{n:,} / {total:,} byte • {speed/1024:.1f} KiB/s • {((total-n)/max(speed,1)):.0f} s transfer tersisa')
                else:
                    action,payload=val;self.busy=False
                    for c in self.controls:c.configure(state='normal')
                    self.ble.configure(state='readonly');self.cancel_btn.configure(state='disabled')
                    if kind=='error':
                        self.status.set('FAILED / BELUM TERVERIFIKASI' if action=='ota' else 'FAILED');self.result.configure(foreground='#dc2626');self.write(payload);messagebox.showerror('ECUPRO',payload);continue
                    self.status.set('READY');self.result.configure(foreground='#166534')
                    if action=='prepare':self.paths=payload;self.write('Candidate ready: '+str(payload[0]))
                    if action in ('read','ota'):
                        self.identity=payload;self.info.set(f'{payload.sn} | FW {payload.fw} | {payload.lock} / {payload.verify}');self.write(self.info.get())
                    if action=='scan':
                        self.devices=payload;self.ble['values']=[x[0] for x in payload];self.device.set('');self.write(f'{len(payload)} scanner terdeteksi');
                        if len(payload)==1:self.ble.current(0)
                    if action=='ota':self.status.set('SUCCESS • v0.9.1 / VALID');self.bar['value']=100;messagebox.showinfo('SUCCESS','Firmware v0.9.1, SN sama dan lisensi VALID. Lanjut uji diagnostik pada simulator.')
        except queue.Empty:pass
        self.root.after(100,self.pump)
    def close(self):
        if self.busy:messagebox.showwarning('Sedang bekerja','Jangan tutup saat proses aktif. Gunakan Cancel transfer jika diperlukan.');return
        self.root.destroy()
if __name__=='__main__':
    root=tk.Tk();App(root);root.mainloop()
