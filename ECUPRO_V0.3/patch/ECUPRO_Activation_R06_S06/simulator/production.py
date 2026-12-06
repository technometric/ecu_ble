"""Production-only scanner activation, independent of simulator USB."""
import hashlib, hmac, pathlib, re, time, threading, queue
import tkinter as tk
from tkinter import ttk
KEY=pathlib.Path.home()/'.config/ecupro/activation.key'
def token_for(sn,key):
    if not re.fullmatch(r'[0-9A-F]{12}',sn) or len(key)!=32: raise ValueError('Invalid SN or key')
    return hmac.new(key,('ECUPRO:V1:'+sn).encode('ascii'),hashlib.sha256).hexdigest().upper()
class ProductionPanel:
    def __init__(self, app):
        self.app=app; self.root=app.root; self.q=queue.Queue(); self.busy=False; self.sn=''; self.token=''; self.bound_port=''
        nb=app.engine.master; p=ttk.Frame(nb,padding=16); nb.add(p,text='Production'); p.columnconfigure(1,weight=1)
        self.port=tk.StringVar(value='/dev/ttyACM0'); self.identity=tk.StringVar(value='—'); self.status=tk.StringVar(value='Not connected'); self.fw=tk.StringVar(value='—'); self.token_status=tk.StringVar(value='Not generated')
        ttk.Label(p,text='HARDWARE ACTIVATION',style='Title.TLabel').grid(row=0,column=0,columnspan=3,sticky='w')
        ttk.Label(p,text='Private production tool • connect scanner USB, not ECU simulator USB',wraplength=850).grid(row=1,column=0,columnspan=3,sticky='w',pady=10)
        for i,(label,var) in enumerate([('Scanner USB port',self.port),('Factory SN',self.identity),('Firmware',self.fw),('Activation status',self.status),('Token',self.token_status)],2):
            ttk.Label(p,text=label).grid(row=i,column=0,sticky='w',pady=5,padx=(0,20))
            if i==2: self.portbox=ttk.Combobox(p,textvariable=var,width=24); self.portbox.grid(row=i,column=1,sticky='ew'); ttk.Button(p,text='Refresh ports',command=self.refresh).grid(row=i,column=2,padx=8)
            else: ttk.Label(p,textvariable=var).grid(row=i,column=1,columnspan=2,sticky='w')
        bar=ttk.Frame(p);bar.grid(row=7,column=0,columnspan=3,sticky='w',pady=16); self.buttons=[]
        for label,fn in [('Read SN',lambda:self.run('read')),('Generate token',self.generate),('Activate + reboot',lambda:self.run('activate')),('Verify',lambda:self.run('verify'))]:
            b=ttk.Button(bar,text=label,command=fn);b.pack(side='left',padx=(0,8)); self.buttons.append(b)
        self.log=tk.Text(p,height=7,bg='#1e293b',fg='#e2e8f0');self.log.grid(row=8,column=0,columnspan=3,sticky='nsew');p.rowconfigure(8,weight=1)
        self.port.trace_add('write',self.invalidate);self.refresh();self.root.after(100,self.poll)
    def refresh(self):
        try:
            from serial.tools import list_ports
            self.portbox['values']=[p.device for p in list_ports.comports()]
        except ImportError: pass
    def invalidate(self,*_):
        self.sn=self.token=self.bound_port='';self.identity.set('—');self.fw.set('—');self.status.set('Read SN again');self.token_status.set('Not generated')
    def generate(self):
        try:
            if self.busy or self.port.get()!=self.bound_port: raise ValueError('Read SN first')
            self.token=token_for(self.sn,KEY.read_bytes());self.token_status.set('Generated (hidden)')
        except Exception as e: self.status.set(str(e))
    def run(self,mode):
        if self.busy:return
        port=self.port.get().strip()
        import os
        sim=getattr(self.app,'serial',None)
        if sim and os.path.realpath(port)==os.path.realpath(sim.port): self.status.set('Disconnect simulator USB or select another port');return
        if mode=='activate' and (not self.token or port!=self.bound_port):self.status.set('Read SN and generate token first');return
        self.busy=True;self.portbox.configure(state='disabled');[b.configure(state='disabled') for b in self.buttons];self.status.set('Working…')
        threading.Thread(target=self.worker,args=(mode,port,self.sn,self.token),daemon=True).start()
    def worker(self,mode,port,sn,token):
        try:
            import serial
            def ask(s,cmd,prefix='ACT:',timeout=4):
                s.reset_input_buffer();s.write((cmd+'\n').encode('ascii'));s.flush();end=time.monotonic()+timeout
                while time.monotonic()<end:
                    line=s.readline().decode('ascii','replace').strip()
                    if line.startswith(prefix):return line
                raise RuntimeError('No scanner response to '+cmd.split()[0])
            def open_port():
                s=serial.Serial();s.port=port;s.baudrate=115200;s.timeout=.2;s.write_timeout=2;s.dtr=False;s.rts=False;s.open();time.sleep(.5);return s
            with open_port() as s:
                fw=ask(s,'GET_FW','ACT:FW:').split(':')[-1]
                if fw!='R06-C3C':raise RuntimeError('Unsupported scanner firmware')
                actual=ask(s,'GET_SN','ACT:SN:').split(':')[-1]
                if not re.fullmatch('[0-9A-F]{12}',actual):raise RuntimeError('Invalid hardware SN')
                status=ask(s,'GET_LOCK')
                if mode=='activate':
                    if actual!=sn:raise RuntimeError('Scanner changed; read SN again')
                    if status!='ACT:UNLOCKED':
                        if ask(s,'ACTIVATE '+token)!='ACT:SAVED_REBOOT_REQUIRED':raise RuntimeError('Activation rejected')
                        s.write(b'REBOOT\n');s.flush();time.sleep(.4)
                elif mode=='verify':status += ' / '+ask(s,'VERIFY')
            if mode=='activate':
                end=time.monotonic()+15
                while True:
                    try:
                        with open_port() as s:
                            if ask(s,'GET_SN','ACT:SN:')!='ACT:SN:'+actual:raise RuntimeError('Different scanner')
                            status=ask(s,'GET_LOCK')+' / '+ask(s,'VERIFY')
                            if status!='ACT:UNLOCKED / ACT:VALID':raise RuntimeError(status)
                        break
                    except Exception:
                        if time.monotonic()>end:raise
                        time.sleep(.5)
            self.q.put((True,port,actual,fw,status))
        except Exception as e:self.q.put((False,port,'','',str(e)))
    def poll(self):
        try:
            ok,port,sn,fw,status=self.q.get_nowait();self.busy=False;self.portbox.configure(state='normal');[b.configure(state='normal') for b in self.buttons]
            if ok:
                if self.sn!=sn:self.token='';self.token_status.set('Not generated')
                self.sn=sn;self.bound_port=port;self.identity.set(sn);self.fw.set(fw)
            self.status.set(status);self.log.insert('end',status+'\n');self.log.see('end')
        except queue.Empty:pass
        self.root.after(100,self.poll)
