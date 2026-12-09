"""S07 production panel; all signing is local, never logs signatures or keys."""
import os, queue, threading
import tkinter as tk
from tkinter import ttk, filedialog, messagebox
from activation_protocol import algorithm, perform, DEFAULT_LEGACY, DEFAULT_ECDSA

class ProductionPanel:
    def __init__(self,app):
        self.app=app;self.root=app.root;self.q=queue.Queue();self.busy=False;self.identity_data=None;self.bound_port=''
        nb=app.engine.master;p=ttk.Frame(nb,padding=16);nb.add(p,text='Production S07');p.columnconfigure(1,weight=1)
        self.port=tk.StringVar(value='/dev/ttyACM0');self.identity=tk.StringVar(value='—');self.fw=tk.StringVar(value='—');self.mode=tk.StringVar(value='—');self.status=tk.StringVar(value='Read SN first');self.key=tk.StringVar(value=str(DEFAULT_ECDSA));self.legacy_key=str(DEFAULT_LEGACY);self.ecdsa_key=str(DEFAULT_ECDSA)
        ttk.Label(p,text='HARDWARE ACTIVATION',style='Title.TLabel').grid(row=0,column=0,columnspan=3,sticky='w')
        ttk.Label(p,text='USB scanner • close serial monitor • disconnect motorcycle ECU and phone BLE',wraplength=900).grid(row=1,column=0,columnspan=3,sticky='w',pady=10)
        for row,(label,var) in enumerate([('Scanner USB port',self.port),('Factory SN',self.identity),('Firmware',self.fw),('Algorithm',self.mode),('Activation status',self.status),('Local activation key',self.key)],2):
            ttk.Label(p,text=label).grid(row=row,column=0,sticky='w',pady=5,padx=(0,16))
            if row==2:
                self.portbox=ttk.Combobox(p,textvariable=var,width=24);self.portbox.grid(row=row,column=1,sticky='ew');self.refresh_btn=ttk.Button(p,text='Refresh ports',command=self.refresh);self.refresh_btn.grid(row=row,column=2,padx=8)
            elif row==7:
                self.keyentry=ttk.Entry(p,textvariable=var);self.keyentry.grid(row=row,column=1,sticky='ew');self.browse=ttk.Button(p,text='Browse…',command=self.choose_key);self.browse.grid(row=row,column=2,padx=8)
            elif row==6:
                self.status_label=ttk.Label(p,textvariable=var,wraplength=650);self.status_label.grid(row=row,column=1,columnspan=2,sticky='w')
            else:ttk.Label(p,textvariable=var).grid(row=row,column=1,columnspan=2,sticky='w')
        bar=ttk.Frame(p);bar.grid(row=8,column=0,columnspan=3,sticky='w',pady=12)
        self.read_btn=ttk.Button(bar,text='READ SN',command=lambda:self.run('read'));self.read_btn.pack(side='left',padx=(0,8))
        self.activate_btn=ttk.Button(bar,text='ACTIVATE + REBOOT',style='Accent.TButton',command=lambda:self.run('activate'));self.activate_btn.pack(side='left',padx=(0,8))
        self.verify_btn=ttk.Button(bar,text='VERIFY',command=lambda:self.run('verify'));self.verify_btn.pack(side='left')
        self.progress=ttk.Progressbar(p,mode='indeterminate');self.progress.grid(row=9,column=0,columnspan=3,sticky='ew',pady=(0,10))
        self.log=tk.Text(p,height=7,bg='#1e293b',fg='#e2e8f0',state='disabled');self.log.grid(row=10,column=0,columnspan=3,sticky='nsew');p.rowconfigure(10,weight=1)
        self.port.trace_add('write',self.invalidate);self.refresh();self.controls();self.root.after(100,self.poll)
    def refresh(self):
        if self.busy:return
        try:
            from serial.tools import list_ports
            self.portbox['values']=[p.device for p in list_ports.comports()]
        except ImportError:self.status.set('Install pyserial first')
    def choose_key(self):
        f=filedialog.askopenfilename(title='Select activation key used for firmware build')
        if f:self.key.set(f);self.remember_key()
    def remember_key(self):
        if self.mode.get()=='HMAC-SHA256':self.legacy_key=self.key.get()
        elif self.mode.get()=='ECDSA P-256':self.ecdsa_key=self.key.get()
    def invalidate(self,*_):
        self.remember_key();self.identity_data=None;self.bound_port='';self.identity.set('—');self.fw.set('—');self.mode.set('—');self.status.set('Read SN again');self.controls()
    def controls(self):
        state='disabled' if self.busy else 'normal'
        for w in (self.portbox,self.refresh_btn,self.keyentry,self.browse,self.read_btn,self.verify_btn):w.configure(state=state)
        self.activate_btn.configure(state='normal' if not self.busy and self.identity_data and not self.identity_data.valid and self.identity_data.lock=='ACT:LOCKED' else 'disabled')
    def append(self,line):
        self.log.configure(state='normal');self.log.insert('end',line+'\n');self.log.see('end');self.log.configure(state='disabled')
    def run(self,mode):
        if self.busy:return
        port=self.port.get().strip();sim=getattr(self.app,'serial',None)
        if not port:self.status.set('Select scanner port');return
        if sim and os.path.realpath(port)==os.path.realpath(sim.port):self.status.set('Scanner port is used by simulator. Disconnect it first.');return
        if mode=='activate':
            if not self.identity_data or self.bound_port!=port:return
            if not messagebox.askyesno('Activate scanner',f'Activate {self.identity_data.sn} / {self.identity_data.fw}?\nDisconnect ECU and keep USB powered.'):return
        self.remember_key();self.busy=True;self.controls();self.progress.start(12);self.status.set('Working…')
        threading.Thread(target=self.worker,args=(port,mode,self.identity_data,self.key.get()),daemon=True).start()
    def worker(self,port,mode,expected,key):
        try:
            result=perform(port,mode,expected,key,progress=lambda msg:self.q.put(('progress',msg)))
            self.q.put(('done',port,result))
        except Exception as e:self.q.put(('error',str(e)))
    def poll(self):
        try:
            while True:
                msg=self.q.get_nowait();kind=msg[0]
                if kind=='progress':self.status.set(msg[1]);self.append(msg[1]);continue
                self.busy=False;self.progress.stop()
                if kind=='done':
                    _,port,result=msg;self.remember_key();self.identity_data=result;self.bound_port=port;self.identity.set(result.sn);self.fw.set(result.fw);mode=algorithm(result.fw);self.mode.set(mode);self.key.set(self.ecdsa_key if mode=='ECDSA P-256' else self.legacy_key)
                    text=result.lock+' / '+result.verification;self.status.set(text);self.status_label.configure(foreground='#4ade80' if result.valid else '#fbbf24');self.append(text)
                else:
                    self.identity_data=None;self.bound_port='';self.status.set(msg[1]);self.status_label.configure(foreground='#f87171');self.append(msg[1])
                self.controls()
        except queue.Empty:pass
        self.root.after(100,self.poll)
