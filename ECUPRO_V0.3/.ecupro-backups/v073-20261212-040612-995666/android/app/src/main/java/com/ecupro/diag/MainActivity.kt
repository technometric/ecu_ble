package com.ecupro.diag

import android.Manifest
import android.app.Activity
import android.app.AlertDialog
import android.bluetooth.*
import android.bluetooth.le.*
import android.content.Intent
import android.content.pm.PackageManager
import android.graphics.Color
import android.graphics.drawable.GradientDrawable
import android.os.*
import android.view.View
import android.view.WindowManager
import android.widget.*
import org.json.JSONArray
import java.util.UUID
import java.util.Locale

@Suppress("DEPRECATION", "MissingPermission")
class MainActivity : Activity() {
    private val handler=Handler(Looper.getMainLooper())
    private val service=UUID.fromString(HondaDiag.SERVICE)
    private val writeId=UUID.fromString(HondaDiag.WRITE)
    private val notifyId=UUID.fromString(HondaDiag.NOTIFY)
    private var gatt:BluetoothGatt?=null
    // Separate handler: lifecycle cancellation must not cancel delayed GATT disposal.
    private val closeHandler=Handler(Looper.getMainLooper())
    private var closingGatt:BluetoothGatt?=null
    private var reconnectFailures=0
    private var activeScan:ScanCallback?=null
    private val scanStarts=ArrayDeque<Long>()
    private var currentEcm:String?=null
    private var identifiedEcm:String?=null
    private val usage by lazy { UsageReporter(applicationContext) }
    private fun usageEvent(kind:String,detail:String="",dtcs:Collection<String> = emptyList(),pages:Int=0){
        if(!original||kind=="app_open")usage.record(kind,appVersion,fwVersion,dbRevision,currentEcm,detail,dtcs,pages)
    }
    private fun reportDtc(detail:String){usageEvent("dtc",detail,codes,dtcPages.size)}
    private fun usageSettings(){
        val info="Bantu peningkatan ECUPRO dengan mengirim ringkasan penggunaan dan kendala diagnostik secara otomatis saat online. Data: ID instalasi acak, versi aplikasi/firmware/database, ECM ID, kode DTC yang dibaca, dan status kesalahan. Tidak mengambil IMEI, nomor HP, lokasi, VIN atau alamat perangkat. Laporan tersimpan di server hingga 30 hari. Diagnostik tetap berfungsi jika tidak setuju. Laporan yang sudah dikirim dapat diminta dihapus melalui admin ECUPRO."
        AlertDialog.Builder(this).setTitle("Pengaturan laporan diagnostik").setMessage(info+"\n\nStatus: "+(if(usage.enabled()) "Aktif • ID: ${usage.id()}" else "Nonaktif"))
            .setPositiveButton("IZINKAN"){_,_->usage.setEnabled(true);usageEvent("app_open");usage.flush()}
            .setNegativeButton("NONAKTIFKAN"){_,_->usage.setEnabled(false)}.show()
    }
    private fun releaseClosing(g:BluetoothGatt){
        if(closingGatt!==g)return
        closingGatt=null
        try{g.close()}catch(_:Exception){}
        nextScanAt=maxOf(nextScanAt,SystemClock.elapsedRealtime()+1000L)
    }
    private fun retireGatt(g:BluetoothGatt){
        closingGatt?.let{releaseClosing(it)}
        closingGatt=g
        try{g.disconnect()}catch(_:Exception){releaseClosing(g);return}
        closeHandler.postDelayed({releaseClosing(g)},1500L)
    }
    private var otaMtu=23
    private var otaPreparing=false
    private var otaPrepareGeneration=0
    private var otaPrepareDialog:AlertDialog?=null
    private fun clearOtaPrepare(){otaPreparing=false;otaPrepareGeneration++;otaPrepareDialog?.dismiss();otaPrepareDialog=null}
    private fun resumeAuto(){if(running&&gattReady&&!ready)autoRetry.scheduleNow(SystemClock.elapsedRealtime())}
    private val ota:DeltaSession by lazy { DeltaSession(this,handler,{ bytes ->
        val g=gatt;val w=writer
        if(g==null||w==null||!gattReady||!allowed())false else {w.writeType=BluetoothGattCharacteristic.WRITE_TYPE_DEFAULT;w.value=bytes;g.writeCharacteristic(w)}
    },{gatt?.let{g->fail(g,"OTA reconnect")}}, {if(initialized){start.isEnabled=ready&&(!unknownEcu||original);dtc.isEnabled=ready&&(!unknownEcu||original);autoRetry.scheduleNow(SystemClock.elapsedRealtime())}}) }
    private fun startFirmware(entry:org.json.JSONObject,pkg:DeltaPackage){
        require(canOfferUpdate()&&gattReady&&!original&&!ready&&fwForUpdate().removePrefix("v")==entry.getString("baseVersion")){"Stop diagnostic, lepas ECU dan pastikan scanner terhubung."}
        val addr=gatt?.device?.address?:error("Scanner belum terhubung")
        val remote=UpdateAvailability.newer(fwForUpdate(),"0.9.4")
        if(!remote){ // v0.9.4 -> v0.9.5 requires the old USB guard one last time.
            require(!busy&&writes.isEmpty()){ "Tunggu koneksi siap; firmware lama memerlukan persiapan melalui USB." }
            ota.start(pkg,otaMtu,addr,entry.getString("version"));if(ota.active){start.isEnabled=false;dtc.isEnabled=false;printButton.isEnabled=false};return
        }
        require(fwVersion!="--"){ "Baca versi FW langsung dahulu, bukan cache." }
        // Stop scheduling AUTO immediately; let an already outstanding diagnostic finish.
        otaPreparing=true;val generation=++otaPrepareGeneration;val deadline=SystemClock.elapsedRealtime()+14000L
        val currentGatt=gatt
        otaPrepareDialog=AlertDialog.Builder(this).setTitle("Firmware Update").setMessage("Menunggu diagnostik idle…").setCancelable(false).setNegativeButton("CANCEL"){_,_->clearOtaPrepare();resumeAuto()}.show()
        fun reject(message:String){clearOtaPrepare();resumeAuto();if(activityStarted&&!isFinishing&&!isDestroyed)AlertDialog.Builder(this).setTitle("FAILED").setMessage(message).setPositiveButton("OK",null).show()}
        fun waitIdle(){
            if(!otaPreparing||generation!=otaPrepareGeneration)return
            if(!activityStarted||gatt!==currentGatt||!gattReady||fwVersion.removePrefix("v")!=entry.getString("baseVersion")){reject("Scanner atau versi firmware berubah.");return}
            if(ready||live||dtcReading||serviceOp!=null){reject("ECU masih aktif. Lepas ECU motor dahulu.");return}
            if(!busy&&writes.isEmpty()&&!autoRetry.inFlight()){
                clearOtaPrepare();try{ota.start(pkg,otaMtu,addr,entry.getString("version"));if(ota.active){start.isEnabled=false;dtc.isEnabled=false;printButton.isEnabled=false}}catch(e:Exception){reject(e.message?:"OTA tidak dapat dimulai")};return
            }
            if(SystemClock.elapsedRealtime()>=deadline){reject("Diagnostik belum idle. Lepas ECU dan cek koneksi; tidak ada retry OTA otomatis.");return}
            handler.postDelayed({waitIdle()},150L)
        }
        waitIdle()
    }
    private var writer:BluetoothGattCharacteristic?=null
    private var scanning=false
    private var running=false
    private var ready=false
    private var live=false
    private var busy=false
    private var primary:Int?=null
    private var original=false
    private var fwVersion="--"
    // R10 USB maintenance discards ASCII commands, including FW?. Use a prior
    // observed version only for the same connected address. Exact base hash is
    // still checked in ESP32 before any erase. Never use cache to confirm success.
    private fun fwForUpdate():String {
        if(fwVersion!="--")return fwVersion
        if(!gattReady||original)return "--"
        val addr=gatt?.device?.address?:return "--"
        return getSharedPreferences("ecupro_ota_identity",MODE_PRIVATE).getString(addr,"--")?:"--"
    }
    private lateinit var appVersion:String
    private lateinit var updates:UpdateCenter
    private var initialized=false
    private var activityStarted=false
    private val bootHandler=Handler(Looper.getMainLooper())
    private val usagePoll=object:Runnable {
        override fun run(){if(!running||!activityStarted)return;if(!ota.active&&!otaPreparing)usage.flush();handler.postDelayed(this,30000L)}
    }
    private val updatePoll=object:Runnable {
        override fun run(){
            if(!activityStarted||!initialized)return
            updates.refresh()
            if(!ota.active&&!otaPreparing&&EcuDatabase(applicationContext).online()){discovery.flush()}
            handler.postDelayed(this,300_000L)
        }
    }
    private fun renderUpdateBadge(count:Int){
        val badge=findViewById<TextView>(R.id.update_badge)
        badge.text=count.toString();badge.visibility=if(count>0)View.VISIBLE else View.GONE
        findViewById<View>(R.id.check_update).contentDescription=if(count>0)"Check updates: $count available" else "Check updates"
    }
    private fun canOfferUpdate()=activityStarted && initialized && !ota.active && !otaPreparing && !live && !dtcReading && serviceOp==null && dtcDialog?.isShowing!=true
    private fun renderVersion(){findViewById<TextView>(R.id.app_version).text="v$appVersion - FW $fwVersion"}
    private fun renderProfile(){val parts=profileName.split("\nECM ID: ",limit=2);profile.text=parts[0];findViewById<TextView>(R.id.ecm_id).text="ECM ID: "+parts.getOrElse(1){"—"}}
    private var lastFrame=0L
    private var connectedAt=0L
    // UI only: GATT readiness is unchanged; do not gate APK updates on it.
    private var dashboardConnected:Boolean?=null
    private fun renderScannerState(){
        val connected=gattReady
        if(dashboardConnected==connected)return
        dashboardConnected=connected
        val panel=findViewById<View>(R.id.diagnostic_content)
        val searching=findViewById<View>(R.id.scanner_searching)
        val radar=findViewById<ScannerRadarView>(R.id.scanner_radar)
        panel.animate().cancel()
        profile.visibility=if(connected)View.VISIBLE else View.GONE
        findViewById<View>(R.id.ecm_id).visibility=if(connected)View.VISIBLE else View.INVISIBLE
        if(connected){
            radar.setSearching(false)
            searching.visibility=View.GONE
            panel.alpha=1f
            panel.visibility=View.VISIBLE
            if(activityStarted && (Build.VERSION.SDK_INT<26 || android.animation.ValueAnimator.areAnimatorsEnabled())){
                panel.alpha=0f
                panel.animate().alpha(1f).setDuration(240L).start()
            }
        }else{
            panel.alpha=1f
            panel.visibility=View.GONE
            profile.text="ECM belum teridentifikasi"
            searching.visibility=View.VISIBLE
            radar.setSearching(true)
        }
    }
    private var gattReady=false
    private var gattStage="IDLE"
    private var scanAttempts=0
    private var scanStarted=0L
    private var nextScanAt=0L
    private var writeStarted=0L
    private var autoAttempts=0
    private val autoRetry=AutoRetry()
    private var deviceName="ESP32"
    private var profileName="ECM ID belum terverifikasi"
    private lateinit var status:TextView
    private lateinit var profile:TextView
    private lateinit var footer:TextView
    private lateinit var start:Button
    private lateinit var dtc:Button
    private lateinit var printButton:Button
    private lateinit var printers:ReceiptPrinter
    private lateinit var highlights:GridLayout
    private lateinit var parameters:GridLayout
    private val cells=linkedMapOf<String,TextView>()
    private val profiles=mutableMapOf<String,MutableList<String>>()
    private val writes=ArrayDeque<String>()
    private val codes=linkedSetOf<String>()
    private var dtcDialog:AlertDialog?=null
    private var dtcBody:TextView?=null
    private var clearAction:Button?=null
    private var resetAction:Button?=null
    private fun serviceButtons(enabled:Boolean){clearAction?.isEnabled=enabled;resetAction?.isEnabled=enabled}
    private fun dtcMessage(message:String){dtcBody?.text=message}
    private fun modernButton(label:String,fill:String,ink:String,action:()->Unit)=Button(this).apply{text=label;isAllCaps=false;setTextColor(Color.parseColor(ink));background=rounded(fill,12);setOnClickListener{action()}}
    private var serviceDialog:AlertDialog?=null
    private var serviceMessage:TextView?=null
    private var serviceOp:String?=null
    private var serviceAck=false
    private var serviceGeneration=0
    private var dtcSeen=false
    private var dtcReading=false
    private var dtcSession=0
    private val dtcPages=linkedSetOf<String>()
    private val manager get()=getSystemService(BLUETOOTH_SERVICE) as BluetoothManager
    private val adapter get()=manager.adapter
    private fun dp(n:Int)=(n*resources.displayMetrics.density+0.5f).toInt()
    private fun rounded(color:String,r:Int)=GradientDrawable().apply{setColor(Color.parseColor(color));cornerRadius=dp(r).toFloat()}
    private val high=listOf("rpm","tps_deg","ect_c","battery_v")
    private val labels=mapOf(
        "rpm" to "Engine RPM", "tps_deg" to "Throttle Position", "ect_c" to "Engine Coolant Temp", "battery_v" to "Voltage Battery",
        "tps_v" to "Throttle Position Volt", "ect_v" to "Sensor ECT Volt", "iat_v" to "Sensor IAT Volt", "iat_c" to "Intake Air Temp",
        "map_v" to "MAP Sensor Volt", "map_raw" to "MAP Sensor (raw)", "speed_raw" to "Vehicle Speed Sensor", "injection_ms" to "Injection Duration",
        "ignition_deg" to "Ignition Timing", "mode" to "Mode", "o2" to "Oxygen Sensor O2", "o2_v" to "Oxygen Sensor O2 Volt", "fuel_trim_ratio" to "Short Term Fuel Trim", "afr_est" to "Air Fuel Ratio",
        "bas" to "Bank Angle Sensor", "ssw" to "Side Stand Switch", "starter" to "Starter Switch", "gear" to "Gear Status", "pump" to "Fuel Pump", "fan" to "Fan",
        "ap1_v" to "AP1 Volt", "ap2_v" to "AP2 Volt", "ap1_deg" to "AP1 Position", "ap2_deg" to "AP2 Position", "tp1_v" to "TP1 Volt", "tp2_v" to "TP2 Volt", "tp1_deg" to "TP1 Position", "tp2_deg" to "TP2 Position")
    override fun onCreate(state:Bundle?) {
        super.onCreate(state)
        window.addFlags(WindowManager.LayoutParams.FLAG_KEEP_SCREEN_ON)
        @Suppress("DEPRECATION")
        appVersion = packageManager.getPackageInfo(packageName, 0).versionName ?: "?"
        setContentView(R.layout.ecupro_splash)
        findViewById<ImageView>(R.id.splash_logo).setImageDrawable(applicationInfo.loadIcon(packageManager))
        findViewById<TextView>(R.id.splash_version).text="v$appVersion"
        loadDatabase()
    }
    private var dbRevision=0
    private var dbStatus=""
    private val discovery by lazy { EcuDiscovery(applicationContext) }
    private var unknownEcu=false
    private var captureOffered=mutableSetOf<String>()
    private fun loadDatabase(){
        val bar=findViewById<ProgressBar>(R.id.splash_progress);bar.isIndeterminate=false;bar.max=100;bar.progress=0
        val label=findViewById<TextView>(R.id.splash_status);label.text="0% • Menyiapkan ECUPRO…"
        Thread {
            try {
                Thread.sleep(350)
                val result=EcuDatabase(applicationContext).load { p,msg ->
                    bootHandler.post {if(!isFinishing&&!isDestroyed){bar.progress=p;label.text="$p% • $msg"}}
                    Thread.sleep(220)
                }
                bootHandler.post {if(!isFinishing&&!isDestroyed){bar.progress=100;label.text="100% • ${result.status}";bootHandler.postDelayed({if(!isFinishing&&!isDestroyed){profiles.putAll(result.db.profiles);dbRevision=result.db.revision;dbStatus=result.status;initDashboard()}},400L)}}
            }catch(e:Exception){bootHandler.post{if(!isFinishing&&!isDestroyed){label.text="Database belum siap";AlertDialog.Builder(this).setTitle("ECU Database").setMessage(e.message?:"Database gagal dimuat").setCancelable(false).setPositiveButton("COBA LAGI"){_,_->loadDatabase()}.setNegativeButton("TUTUP"){_,_->finish()}.show()}}}
        }.start()
    }
    private fun offerDiscovery(force:Boolean=false){
        if(!unknownEcu||original||!activityStarted||ota.active||otaPreparing)return
        val report=discovery.snapshot(appVersion,fwVersion,dbRevision)?:return
        val id=report.getString("ecmId");if(force)captureOffered.remove(id);if(!captureOffered.add(id))return
        AlertDialog.Builder(this).setTitle("ECU baru terdeteksi").setMessage("ECM ID: $id\nProfil belum terdaftar. Kirim log komunikasi diagnostik, versi aplikasi, firmware dan database ke ECUPRO untuk analisis? Tidak mengirim alamat perangkat atau data akun.")
            .setNegativeButton("NANTI",null).setPositiveButton("KIRIM LOG"){_,_->
                try{discovery.enqueue(report);Toast.makeText(this,"Log disimpan. Mengirim ke server…",Toast.LENGTH_SHORT).show();discovery.flush{ok->handler.post{if(activityStarted)Toast.makeText(this,if(ok)"Log terkirim" else "Log tersimpan; akan dicoba lagi",Toast.LENGTH_LONG).show()}}}catch(e:Exception){captureOffered.remove(id);Toast.makeText(this,e.message?:"Gagal menyimpan log",Toast.LENGTH_LONG).show()}
            }.show()
    }
    private fun initDashboard(){
        setContentView(R.layout.activity_main)
        renderVersion()
        status=findViewById(R.id.status);profile=findViewById(R.id.profile);footer=findViewById(R.id.footer);start=findViewById(R.id.live);dtc=findViewById(R.id.dtc);printButton=findViewById(R.id.print_receipt)
        printers=ReceiptPrinter(this)
        updates=UpdateCenter(this,{fwForUpdate()},{renderUpdateBadge(it)},{canOfferUpdate()},{entry,pkg->startFirmware(entry,pkg)},{fwVersion=="--"})
        renderUpdateBadge(0)
        findViewById<View>(R.id.check_update).setOnClickListener{if(!canOfferUpdate()) Toast.makeText(this,"Stop diagnostic terlebih dahulu",Toast.LENGTH_SHORT).show() else updates.check()}
        highlights=findViewById(R.id.highlights);parameters=findViewById(R.id.parameters)
        findViewById<View>(R.id.header).background=rounded("#20254E",12)
        if(Build.VERSION.SDK_INT>=35) findViewById<View>(R.id.root).setOnApplyWindowInsetsListener { v,insets ->
            val x=insets.getInsets(android.view.WindowInsets.Type.systemBars());v.setPadding(dp(8)+x.left,dp(8)+x.top,dp(8)+x.right,dp(8)+x.bottom);insets }
        resetCells()
        renderScannerState()
        footer.text="ECUPRO v$appVersion • $dbStatus"
        start.setOnClickListener {
            if(unknownEcu&&!original)return@setOnClickListener
            if(live){send("HENTI");live=false;start.text="Start Live";status.text="Live berhenti • nilai terakhir";footer.text="HOLD • bukan data realtime"}
            else {if(send("LIVE")){usageEvent("live_started");live=true;start.text="Stop Live";lastFrame=SystemClock.elapsedRealtime();status.text="Menunggu live data…"}}
        }
        dtc.setOnClickListener { showDtc() }
        profile.setOnClickListener { if(unknownEcu)offerDiscovery(true) }
        printButton.setOnClickListener { showPrint() }
        findViewById<View>(R.id.usage_settings).setOnClickListener{usageSettings()}
        initialized=true
        if(activityStarted)startDashboard()
    }
    override fun onDestroy(){bootHandler.removeCallbacksAndMessages(null);if(::updates.isInitialized)updates.dispose();if(::printers.isInitialized)printers.close();super.onDestroy()}
    private fun startDashboard(){running=true;nextScanAt=maxOf(nextScanAt,SystemClock.elapsedRealtime()+500L);scanAttempts=0;handler.removeCallbacks(watchdog);handler.post(watchdog);handler.removeCallbacks(updatePoll);handler.post(updatePoll);handler.removeCallbacks(usagePoll);handler.post(usagePoll);checkPermissions();if(usage.enabled()){usageEvent("app_open");usage.flush()}}
    override fun onStart(){super.onStart();activityStarted=true;if(initialized)startDashboard()}
    override fun onStop(){activityStarted=false;if(!initialized){super.onStop();return};updates.backgrounded();clearOtaPrepare();ota.stop();running=false;serviceGeneration++;serviceOp=null;serviceDialog?.dismiss();serviceDialog=null;handler.removeCallbacksAndMessages(null);stopScan();if(dtcReading)reportDtc("interrupted");if(gatt!=null && allowed() && live && !busy)try{writer?.let{it.value="HENTI".toByteArray();gatt?.writeCharacteristic(it)}}catch(_:Exception){};closeConnection();super.onStop()}
    private fun allowed()=permissions().all{checkSelfPermission(it)==PackageManager.PERMISSION_GRANTED}
    private fun permissions()=if(Build.VERSION.SDK_INT>=31) arrayOf(Manifest.permission.BLUETOOTH_SCAN,Manifest.permission.BLUETOOTH_CONNECT) else arrayOf(Manifest.permission.ACCESS_FINE_LOCATION)
    private fun checkPermissions(){if(!allowed())requestPermissions(permissions(),10) else beginScan()}
    override fun onRequestPermissionsResult(requestCode:Int,permissions:Array<String>,grantResults:IntArray){super.onRequestPermissionsResult(requestCode,permissions,grantResults);if(requestCode==10){if(allowed())beginScan() else status.text="Izin koneksi diperlukan"}}
    private fun beginScan(){
        if(!running||scanning||gatt!=null||closingGatt!=null||!allowed()||SystemClock.elapsedRealtime()<nextScanAt)return
        if(adapter==null){status.text="Koneksi perangkat tidak tersedia";return}
        if(!adapter.isEnabled){status.text="Aktifkan koneksi perangkat";return}
        val scanner=adapter.bluetoothLeScanner ?: run {
            status.text="Menunggu perangkat tersedia…";nextScanAt=SystemClock.elapsedRealtime()+3000;return
        }
        val scanNow=SystemClock.elapsedRealtime()
        while(scanStarts.isNotEmpty()&&scanNow-scanStarts.first()>=30_000L)scanStarts.removeFirst()
        if(scanStarts.size>=4){nextScanAt=maxOf(nextScanAt,scanStarts.first()+30_500L);status.text="Menunggu pencarian perangkat…";return}
        scanStarts.addLast(scanNow)
        scanAttempts++
        status.text="Mencari perangkat (#$scanAttempts)…";scanning=true;scanStarted=SystemClock.elapsedRealtime()
        android.util.Log.d("ECUPRO_BT","SCAN START #$scanAttempts (software UUID/name filter)")
        try {
            val cb=newScanCallback();activeScan=cb;scanner.startScan(null,ScanSettings.Builder().setScanMode(ScanSettings.SCAN_MODE_LOW_LATENCY).build(),cb)
        } catch(e:Exception) {
            stopScan();nextScanAt=SystemClock.elapsedRealtime()+5000
            android.util.Log.w("ECUPRO_BT","SCAN START failed",e)
            status.text="Pencarian gagal • ulang otomatis";usageEvent("scan_timeout")
        }
    }
    private fun stopScan(){val old=activeScan;activeScan=null;scanning=false;if(old!=null&&allowed()){try{adapter?.bluetoothLeScanner?.stopScan(old)}catch(_:Exception){}}}
    private fun newScanCallback()=object:ScanCallback(){override fun onScanResult(type:Int,result:ScanResult){val source=this;handler.post{
        if(source!==activeScan||!running||!scanning||gatt!=null||closingGatt!=null)return@post
        if(ota.expectedAddress?.let{it!=result.device.address}==true)return@post
        val name=result.scanRecord?.deviceName?:try{result.device.name.orEmpty()}catch(_:SecurityException){""}
        val hasService=result.scanRecord?.serviceUuids?.contains(ParcelUuid(service))==true
        if(name!="ECUPRO-DEV"&&name!="ANALIST_PRO"&&!hasService)return@post
        android.util.Log.d("ECUPRO_BT","Found name=$name address=${result.device.address} service=$hasService rssi=${result.rssi}")
        stopScan();gattStage="CONNECT";original=name=="ANALIST_PRO";deviceName=name.ifBlank { "ECUPRO-DEV" };status.text="Menghubungkan perangkat…";connectedAt=SystemClock.elapsedRealtime()
        try{gatt=result.device.connectGatt(this@MainActivity,false,callback,BluetoothDevice.TRANSPORT_LE);if(gatt==null)nextScanAt=SystemClock.elapsedRealtime()+2000}catch(e:Exception){nextScanAt=SystemClock.elapsedRealtime()+2000;status.text="Koneksi gagal • ulang otomatis";usageEvent("connection_error","CONNECT") }
    }};override fun onScanFailed(errorCode:Int){val source=this;handler.post{if(source!==activeScan||!running||!scanning)return@post;usageEvent("scan_timeout");stopScan();nextScanAt=SystemClock.elapsedRealtime()+if(errorCode==6) 30000 else 5000;android.util.Log.w("ECUPRO_BT","SCAN FAILED code=$errorCode attempt=$scanAttempts");status.text="Pencarian gagal • ulang otomatis"}}}
    private val callback=object:BluetoothGattCallback(){
        override fun onConnectionStateChange(g:BluetoothGatt,s:Int,newState:Int){closeHandler.post{
            if(g===closingGatt){if(newState==BluetoothProfile.STATE_DISCONNECTED)releaseClosing(g);return@post}
            if(g!==gatt||!running)return@post
            android.util.Log.d("ECUPRO_BT","GATT status=$s state=$newState stage=$gattStage")
            if(s==BluetoothGatt.GATT_SUCCESS&&newState==BluetoothProfile.STATE_CONNECTED){
                status.text="Menyiapkan koneksi…";gattStage="DISCOVERY";connectedAt=SystemClock.elapsedRealtime()
                handler.postDelayed({if(g===gatt && gattStage=="DISCOVERY"){
                    val ok=g.discoverServices();android.util.Log.d("ECUPRO_BT","discoverServices=$ok")
                    if(!ok)fail(g,"Identifikasi perangkat gagal")
                }},400)
            }else fail(g,"Perangkat terputus ($s/$newState)")
        }}
        override fun onServicesDiscovered(g:BluetoothGatt,s:Int){handler.post{
            if(g!==gatt||gattStage!="DISCOVERY")return@post
            android.util.Log.d("ECUPRO_BT","Services status=$s UUIDs=${g.services.map{it.uuid}}")
            if(s!=0){fail(g,"Layanan perangkat gagal ($s)");return@post}
            val svc=g.getService(service);writer=svc?.getCharacteristic(writeId);val notify=svc?.getCharacteristic(notifyId)
            android.util.Log.d("ECUPRO_BT","Characteristics=${svc?.characteristics?.map{it.uuid}}")
            if(writer==null||notify==null){fail(g,"Layanan perangkat tidak tersedia");return@post}
            gattStage="MTU";connectedAt=SystemClock.elapsedRealtime()
            val ok=g.requestMtu(247);android.util.Log.d("ECUPRO_BT","requestMtu(247)=$ok")
            if(!ok)fail(g,"Permintaan MTU gagal")
        }}
        override fun onMtuChanged(g:BluetoothGatt,mtu:Int,s:Int){handler.post{
            if(g!==gatt)return@post
            android.util.Log.d("ECUPRO_BT","MTU=$mtu status=$s stage=$gattStage")
            if(gattStage!="MTU")return@post
            otaMtu=if(s==0)mtu else 23
            if(s!=0||mtu<64){fail(g,"MTU tidak mencukupi ($mtu/$s)");return@post}
            val ch=g.getService(service)?.getCharacteristic(notifyId)
            val desc=ch?.getDescriptor(UUID.fromString("00002902-0000-1000-8000-00805f9b34fb"))
            if(ch==null||desc==null){fail(g,"Karakteristik/CCCD tidak tersedia");return@post}
            val local=g.setCharacteristicNotification(ch,true)
            android.util.Log.d("ECUPRO_BT","setNotification=$local")
            if(!local){fail(g,"Konfigurasi penerimaan gagal");return@post}
            gattStage="CCCD";connectedAt=SystemClock.elapsedRealtime()
            desc.value=BluetoothGattDescriptor.ENABLE_NOTIFICATION_VALUE
            val ok=g.writeDescriptor(desc);android.util.Log.d("ECUPRO_BT","writeCCCD=$ok")
            if(!ok)fail(g,"Penulisan CCCD gagal")
        }}
        override fun onDescriptorWrite(g:BluetoothGatt,d:BluetoothGattDescriptor,s:Int){handler.post{
            if(g!==gatt||gattStage!="CCCD"||d.uuid!=UUID.fromString("00002902-0000-1000-8000-00805f9b34fb"))return@post
            android.util.Log.d("ECUPRO_BT","CCCD status=$s")
            if(s!=0){fail(g,"Konfigurasi penerimaan gagal ($s)");return@post}
            gattStage="READY";gattReady=true;autoAttempts=0;reconnectFailures=0;usageEvent("scanner_connected")
            renderScannerState()
            if(original){ready=true;start.isEnabled=true;dtc.isEnabled=true;status.text="Perangkat terhubung";profile.text="ECM belum teridentifikasi";findViewById<TextView>(R.id.ecm_id).text="ECM ID: —"}
            else {updates.firmwareChanged();send("FW?");autoRetry.scheduleNow(SystemClock.elapsedRealtime());tryAuto()}
        }}
        override fun onCharacteristicWrite(g:BluetoothGatt,c:BluetoothGattCharacteristic,s:Int){handler.post{if(g!==gatt)return@post;if(ota.transferring){ota.onWrite(s);return@post};busy=false;writeStarted=0;if(s!=0){writes.clear();fail(g,"Command gagal ($s)")}else flushWrites()}}
        override fun onCharacteristicChanged(g:BluetoothGatt,c:BluetoothGattCharacteristic){val data=c.value.copyOf();handler.post{if(g===gatt&&c.uuid==notifyId)receive(data)}}
        override fun onCharacteristicChanged(g:BluetoothGatt,c:BluetoothGattCharacteristic,value:ByteArray){val data=value.copyOf();handler.post{if(g===gatt&&c.uuid==notifyId)receive(data)}}
    }
    private fun fail(g:BluetoothGatt,reason:String){if(g!==gatt)return;android.util.Log.w("ECUPRO_BT","stage=$gattStage reason=$reason");if(!ota.active&&!otaPreparing){usageEvent("connection_error",gattStage);if(dtcReading)reportDtc("interrupted")};closeConnection();reconnectFailures=(reconnectFailures+1).coerceAtMost(4);nextScanAt=maxOf(nextScanAt,SystemClock.elapsedRealtime()+minOf(15000L,2000L*reconnectFailures));status.text="Koneksi terputus • menghubungkan kembali…";profile.text="ECM belum teridentifikasi";findViewById<TextView>(R.id.ecm_id).text="ECM ID: —";footer.text="Perangkat terputus";resetCells()}
    private fun tryAuto(){
        if(!running||ota.active||otaPreparing||!gattReady||original||ready||busy||writes.isNotEmpty())return
        val now=SystemClock.elapsedRealtime()
        if(!autoRetry.canSend(now))return
        autoAttempts++
        status.text="Mencari ECU (#$autoAttempts)…"
        footer.text="Menunggu respons ECU"
        autoRetry.sent(now)
        discovery.reset();unknownEcu=false
        if(!send("AUTO"))autoRetry.failed(now)
    }
    private fun ecuUnavailable(reason:String){
        usageEvent("ecu_error",when(reason){"init ECU gagal"->"init_failed";"Data ECU belum ditemukan"->"no_table";"ECU terputus"->"ecu_lost";"live data timeout"->"live_timeout";else->"no_response"});if(dtcReading)reportDtc("interrupted");currentEcm=null;identifiedEcm=null
        offerDiscovery();discovery.reset();unknownEcu=false
        if(serviceOp!=null)finishService(false,"ECU terputus; hasil operasi tidak diketahui.")
        ready=false;live=false;start.isEnabled=false;dtc.isEnabled=false;start.text="Start Live"
        primary=null;profileName="ECM ID belum terverifikasi";profile.text="ECM belum teridentifikasi";findViewById<TextView>(R.id.ecm_id).text="ECM ID: —";resetCells()
        status.text="$reason • ulang otomatis"
        footer.text="Mencoba kembali dalam 2,5 detik"
        autoRetry.failed(SystemClock.elapsedRealtime())
    }
    private fun closeConnection(){offerDiscovery();discovery.reset();unknownEcu=false;if(gatt!=null)ota.lost();otaMtu=23;gattReady=false;fwVersion="--";renderVersion();if(::updates.isInitialized)updates.firmwareChanged();findViewById<TextView>(R.id.ecm_id).text="ECM ID: —";if(serviceOp!=null)finishService(false,"Koneksi terputus; hasil operasi tidak diketahui.");printButton.isEnabled=false;codes.clear();dtcSeen=false;dtcReading=false;dtcSession++;val oldGatt=gatt;gatt=null;oldGatt?.let{retireGatt(it)};currentEcm=null;identifiedEcm=null;writer=null;gattReady=false;gattStage="IDLE";autoRetry.cancel();autoAttempts=0;writes.clear();busy=false;writeStarted=0;ready=false;live=false;start.isEnabled=false;start.text="Start Live";dtc.isEnabled=false;primary=null;profileName="ECM ID belum terverifikasi";dtcDialog?.dismiss();renderScannerState()}
    private fun send(command:String):Boolean{if((ota.active&&!(ota.verifying&&command=="FW?"))||!gattReady||writer==null||gatt==null||!allowed())return false;writes.addLast(command);flushWrites();return gatt!=null}
    private fun flushWrites(){if(busy||writes.isEmpty())return;val g=gatt?:return;val w=writer?:return;w.writeType=BluetoothGattCharacteristic.WRITE_TYPE_DEFAULT;val command=writes.removeFirst();android.util.Log.d("ECUPRO_TX",command);if(!ota.active&&!otaPreparing&&!original&&command in listOf("AUTO","INIT","ID"))discovery.capture("TX",command.toByteArray(Charsets.US_ASCII));w.value=command.toByteArray(Charsets.US_ASCII);busy=true;writeStarted=SystemClock.elapsedRealtime();if(!g.writeCharacteristic(w)){busy=false;writes.clear();fail(g,"Pengiriman perintah gagal")}}
    private fun resetCells(){printButton.isEnabled=false;codes.clear();dtcSeen=false;dtcReading=false;dtcSession++;cells.clear();highlights.removeAllViews();parameters.removeAllViews();high.forEach{cell(it,true).text="—"}}
    private fun cell(key:String,major:Boolean=false):TextView=cells.getOrPut(key){
        val grid=if(major)highlights else parameters;val item=layoutInflater.inflate(R.layout.item_parameter,grid,false)
        item.background=rounded("#FFFFFF",12)
        val pos=grid.childCount;item.layoutParams=GridLayout.LayoutParams(GridLayout.spec(pos/2),GridLayout.spec(pos%2,1f)).apply{width=0;height=if(major)dp(82) else android.view.ViewGroup.LayoutParams.WRAP_CONTENT;setMargins(dp(4),dp(4),dp(4),dp(4))}
        item.findViewById<TextView>(R.id.label).text=labels[key]?:key
        val value=item.findViewById<TextView>(R.id.value);if(major)value.textSize=25f
        value.text="—";grid.addView(item);value
    }
    private fun format(key:String,v:Double):String{val (digits,unit)=when(key){"rpm"->0 to "";"battery_v"->1 to "V";"ect_c","iat_c"->1 to "°C";"injection_ms"->5 to "ms";"speed_raw"->0 to "km/h";"o2_v"->4 to "V";"o2","fuel_trim_ratio","afr_est"->4 to "";else->when{key.endsWith("_v")->5 to "V";key.endsWith("_deg")->1 to "°";else->0 to ""}};return String.format(Locale.US,"%.${digits}f",v)+if(unit.isEmpty())"" else " $unit"}
    private fun receive(b:ByteArray){if(b.isEmpty()||(ota.active&&b[0]!=33.toByte()))return;android.util.Log.d("ECUPRO_RX",b.joinToString(" "){"%02X".format(it.toInt() and 255)})
        if(!ota.active&&!otaPreparing&&!original)discovery.capture("RX",b)
        if(b[0]==33.toByte()) {
            val msg=b.toString(Charsets.US_ASCII)
            if(msg.startsWith("!O:")){ota.onNotify(msg);return}
            if(ota.active&&!msg.startsWith("!FW:"))return
            if(msg.startsWith("!FW:")){fwVersion="v"+msg.substringAfter(":").trim().removePrefix("v");renderVersion();gatt?.let{g->if(fwVersion.matches(Regex("v[0-9]+[.][0-9]+[.][0-9]+")))getSharedPreferences("ecupro_ota_identity",MODE_PRIVATE).edit().putString(g.device.address,fwVersion).apply()};updates.firmwareChanged();gatt?.let{ota.version(it.device.address,fwVersion)};return}
            if(msg.startsWith("!S60:")) {
                if(serviceOp==null)return
                when(msg.substringAfter(":")) {
                    "WORKING" -> serviceMessage?.text="Mengirim perintah…"
                    "ACK" -> {serviceAck=true;serviceMessage?.text="ACK diterima. Membaca ulang DTC…"}
                    "ENGINE_ON" -> finishService(false,"Mesin masih hidup. Matikan mesin terlebih dahulu.")
                    "NOT_READY","SESSION" -> finishService(false,"Sesi ECU tidak valid. Perintah tidak dikirim.")
                    "NO_ACK" -> finishService(false,"Tidak ada ACK valid. Hasil operasi tidak diketahui; jangan ulang otomatis.")
                };return
            }
            if(msg.startsWith("!DTC_END:")){
                if(!dtcReading)return
                dtcReading=false; start.isEnabled=ready&&(!unknownEcu||original); dtc.isEnabled=ready&&(!unknownEcu||original)
                val n=dtcPages.size
                if(serviceOp==null && !original) {
                    serviceButtons(n>0)
                }
                dtcSeen=n==5 && msg.substringAfter(":").toIntOrNull()==5;reportDtc(if(dtcSeen)"complete" else "partial");usage.flush()
                val result="Halaman valid: $n/5 (cakupan terbatas).\n"+if(codes.isEmpty()) "Tidak ada kode pada halaman yang diterima; bukan konfirmasi bebas DTC." else codes.joinToString("\n") { DtcDiag.describe(it) }
                dtcMessage(result)
                if(serviceOp!=null && serviceAck) {
                    if(serviceOp=="RESET_ECM") finishService(true,"ECU menerima perintah reset. Adaptasi belum diverifikasi. Halaman DTC: $n/5.")
                    else if(dtcSeen && codes.isEmpty()) finishService(true,"Clear DTC diterima; lima halaman yang diperiksa kosong.")
                    else finishService(false,"ACK Clear DTC diterima, tetapi hasil penghapusan belum terverifikasi. Halaman $n/5; kode tersisa ${codes.size}.")
                };return
            }
            when(b.toString(Charsets.US_ASCII)){
            "!INIT_OK"->status.text="ECU merespons • identifikasi…"
            "!INIT_FAIL"->if(!original)ecuUnavailable("init ECU gagal") else status.text="Inisialisasi ECU gagal"
            "!NO_TABLE"->if(!original)ecuUnavailable("Data ECU belum ditemukan") else status.text="Data ECU belum ditemukan"
            "!ECU_LOST"->if(!original)ecuUnavailable("ECU terputus") else status.text="ECU terputus"
            "!READY"->{autoRetry.cancel();autoAttempts=0;ready=true;start.isEnabled=!unknownEcu;dtc.isEnabled=!unknownEcu;status.text=if(unknownEcu)"ECU belum terdaftar" else "ECU siap • belum live";footer.text=if(unknownEcu)"Tap profil ECU untuk kirim log" else "Snapshot • belum live";if(unknownEcu)offerDiscovery()}
            "!LIVE"->status.text="Live diagnostic"
            "!STOP"->{live=false;start.text="Start Live";status.text="Live berhenti • nilai terakhir";footer.text="HOLD • nilai terakhir"}
            "!DTC_BEGIN"->{dtcReading=true; dtcPages.clear(); codes.clear(); dtcSeen=false}
            "!DTC_NOT_READY"->{reportDtc("not_ready");dtcReading=false; start.isEnabled=ready&&(!unknownEcu||original); dtc.isEnabled=ready&&(!unknownEcu||original); dtcMessage("ECU belum siap")}
            "!DTC_PENDING"->dtcMessage("Request DTC K-Line belum tervalidasi pada firmware baru. Gunakan perangkat asli untuk pengujian DTC.")
        };return}
        HondaDiag.ecuId(b)?.let{id->unknownEcu=!profiles.containsKey(id);currentEcm=id;if(identifiedEcm!=id){identifiedEcm=id;usageEvent("ecu_identified",if(unknownEcu)"unknown" else "known");usage.flush()};if(!original)discovery.identify(id,!unknownEcu);if(unknownEcu&&!original){if(live){send("HENTI");live=false;start.text="Start Live"};start.isEnabled=false;dtc.isEnabled=false;dtcDialog?.dismiss();resetCells();if(ready)offerDiscovery()}else if(ready&&!dtcReading&&serviceOp==null){start.isEnabled=true;dtc.isEnabled=true};profileName=(profiles[id]?.distinct()?.joinToString(" / ")?:"ECU tidak dikenal")+"\nECM ID: $id";renderProfile();return}
        if(unknownEcu&&!original)return
        val sample=HondaDiag.decode(b)
        if(sample!=null){
            if(sample.table in listOf(0x10,0x11,0x13,0x16,0x17)&&primary!=sample.table){if(primary!=null)resetCells();primary=sample.table;renderProfile();android.util.Log.d("ECUPRO_RX","Primary table %02X".format(sample.table))}
            sample.values.forEach{(k,v)->cell(k,k in high).text=format(k,v)}
            if(sample.table==0x16)sample.values["tp1_deg"]?.let{cell("tps_deg",true).text=format("tps_deg",it)}
            if(sample.table==0xd1) listOf("bas","ssw","starter","gear","pump","fan").forEach{k->if(k in cells && k !in sample.flags) cells[k]?.text="—"}
            sample.flags.forEach{(k,v)->if(k in labels && !(primary==0x17 && k=="gear"))cell(k,k in high).text=if(v=="duplicate mismatch")"—" else v}
            printButton.isEnabled=true;lastFrame=SystemClock.elapsedRealtime();if(live){status.text="Live diagnostic";footer.text="LIVE • frame valid"};return
        }
        if(dtcReading || (original && dtcDialog?.isShowing==true)) {
            val page=DtcDiag.decode(b) ?: return
            if(!original && page.page !in 1..(if(page.service==0x73)2 else 3))return
            dtcPages.add("%02X/%02X".format(page.service,page.page))
            codes.addAll(page.codes)
            dtcMessage("Halaman valid: ${dtcPages.size}\n"+codes.joinToString("\n") { DtcDiag.describe(it) })
        }
    }
    private fun showPrint(){
        if(!printButton.isEnabled || cells.values.none{it.text.toString()!="—"})return
        val now=SystemClock.elapsedRealtime()
        val mode=if(live && now-lastFrame<=3000) "LIVE snapshot" else "HOLD / nilai terakhir"
        val ordered=(high+labels.keys).distinct().filter{it in cells}
        val rows=ordered.map{k -> (labels[k]?:k) to (cells[k]?.text?.toString()?.ifBlank{"—"}?:"—")}
        val report=ReceiptFormat.render(profileName,mode,rows,java.util.Date(),
            codes.map { DtcDiag.describe(it) },dtcSeen)
        printers.choose(report)
    }
    private fun showDtc(){
        if(!ready || (unknownEcu&&!original) || dtcReading || serviceOp!=null)return
        if(live){send("HENTI");live=false;start.text="Start Live"}
        codes.clear();dtcPages.clear();dtcSeen=false;dtcReading=true
        val session=++dtcSession
        start.isEnabled=false;dtc.isEnabled=false
        val panel=LinearLayout(this).apply{orientation=LinearLayout.VERTICAL;setPadding(dp(20),dp(12),dp(20),dp(18))}
        val body=TextView(this).apply{text="Membaca DTC…";textSize=15f;setTextColor(Color.parseColor("#403780"));setPadding(0,0,0,dp(16))};dtcBody=body
        val scroll=ScrollView(this).apply{addView(body)};panel.addView(scroll,LinearLayout.LayoutParams(-1,dp(180)))
        panel.addView(modernButton("READ DTC","#51469B","#FFFFFF"){if(!dtcReading){dtcDialog?.dismiss();showDtc()}},LinearLayout.LayoutParams(-1,dp(48)))
        val row=LinearLayout(this).apply{orientation=LinearLayout.HORIZONTAL};panel.addView(row)
        clearAction=modernButton("CLEAR DTC","#FFF3DF","#A65A00"){confirmService("CLEAR_DTC")}
        resetAction=modernButton("RESET ECM","#FDE9E9","#B91C1C"){confirmService("RESET_ECM")}
        for(button in listOf(clearAction!!,resetAction!!)){row.addView(button,LinearLayout.LayoutParams(0,dp(56),1f).apply{setMargins(dp(3),dp(6),dp(3),dp(6))})}
        panel.addView(TextView(this).apply{text="Engine OFF • Ignition ON";textSize=12f})
        dtcDialog=AlertDialog.Builder(this).setTitle("ECUPRO • DTC").setView(panel).setPositiveButton("Tutup",null).create()
        dtcDialog?.show();serviceButtons(false)
        send("DTC")
        handler.postDelayed({if(session==dtcSession && dtcReading){reportDtc("timeout");usage.flush();dtcReading=false;start.isEnabled=ready&&(!unknownEcu||original);dtc.isEnabled=ready&&(!unknownEcu||original);dtcMessage("Pembacaan belum lengkap (${dtcPages.size} halaman).\n"+codes.joinToString("\n") { DtcDiag.describe(it) })}},8000)
    }
    private fun confirmService(op:String) {
        if(!ready || original || unknownEcu || dtcReading || serviceOp!=null)return
        val title=if(op=="RESET_ECM") "Reset ECM" else "Clear DTC"
        val panel=LinearLayout(this).apply{orientation=LinearLayout.VERTICAL;setPadding(dp(24),dp(10),dp(24),dp(18))}
        panel.addView(TextView(this).apply{text="⚠";textSize=32f;gravity=android.view.Gravity.CENTER;setTextColor(Color.parseColor("#D97706"))})
        panel.addView(TextView(this).apply{text=if(op=="RESET_ECM") "Nilai adaptasi ECM dapat kembali ke awal." else "Kode DTC tersimpan dapat terhapus. Simpan laporan terlebih dahulu.";textSize=16f})
        panel.addView(TextView(this).apply{text="\n• Kontak ON\n• Mesin MATI\n• Tegangan baterai stabil\n\nJangan matikan kontak atau lepas scanner.";setTextColor(Color.parseColor("#A65A00"))})
        val dialog=AlertDialog.Builder(this).setTitle("$title?").setView(panel).create()
        val row=LinearLayout(this);panel.addView(row)
        row.addView(modernButton("CANCEL","#F0EFF5","#403780"){dialog.dismiss()},LinearLayout.LayoutParams(0,dp(52),1f))
        row.addView(modernButton(title.uppercase(),"#51469B","#FFFFFF"){dialog.dismiss();beginService(op)},LinearLayout.LayoutParams(0,dp(52),1f).apply{leftMargin=dp(8)})
        dialog.show()
    }
    private fun beginService(op:String) {
        if(!ready || original || unknownEcu || dtcReading || serviceOp!=null)return
        dtcDialog?.dismiss();serviceOp=op;serviceAck=false
        val generation=++serviceGeneration
        start.isEnabled=false;dtc.isEnabled=false;printButton.isEnabled=false
        live=false;start.text="Start Live"
        val title=if(op=="RESET_ECM") "Resetting ECM…" else "Clearing DTC…"
        val panel=LinearLayout(this).apply{orientation=LinearLayout.VERTICAL;setPadding(dp(24),dp(12),dp(24),dp(20))}
        serviceMessage=TextView(this).apply{text="Memeriksa sesi ECU dan RPM…";textSize=15f}
        panel.addView(serviceMessage!!)
        panel.addView(ProgressBar(this,null,android.R.attr.progressBarStyleHorizontal).apply{isIndeterminate=true},LinearLayout.LayoutParams(-1,dp(24)))
        panel.addView(TextView(this).apply{text="Jangan matikan kontak."})
        serviceDialog=AlertDialog.Builder(this).setTitle(title).setView(panel).setCancelable(false).create().also{it.show()}
        if(!send(op)){finishService(false,"Perintah tidak terkirim.");return}
        handler.postDelayed({if(generation==serviceGeneration && serviceOp!=null){
            val note=if(serviceAck) "ACK diterima; pembacaan ulang belum lengkap." else "Timeout. Hasil operasi tidak diketahui. Jangan ulang otomatis."
            finishService(false,note)
            // Disconnect to discard any late replies rather than reuse them.
            gatt?.let{fail(it,"Service timeout")}
        }},12000)
    }
    private fun finishService(ok:Boolean,message:String) {
        val op=serviceOp?:return
        serviceOp=null;serviceGeneration++;dtcReading=false;dtcSession++
        serviceDialog?.dismiss();serviceDialog=null;serviceMessage=null
        start.isEnabled=ready&&(!unknownEcu||original);dtc.isEnabled=ready&&(!unknownEcu||original)
        if(!running || isFinishing)return
        val color=Color.parseColor(if(ok) "#15803D" else "#DC2626")
        val panel=LinearLayout(this).apply{orientation=LinearLayout.VERTICAL;setPadding(dp(24),dp(16),dp(24),dp(16))}
        panel.addView(TextView(this).apply{text=if(ok) "✓ SUCCESS" else "✕ FAILED";textSize=28f;setTextColor(color);gravity=android.view.Gravity.CENTER;setTypeface(null,android.graphics.Typeface.BOLD)})
        panel.addView(TextView(this).apply{text=message;textSize=16f;setPadding(0,dp(16),0,0)})
        val result=AlertDialog.Builder(this).setTitle(if(op=="RESET_ECM") "Reset ECM" else "Clear DTC").setView(panel).setPositiveButton("OK",null).create()
        result.show();result.getButton(AlertDialog.BUTTON_POSITIVE).setTextColor(color)
    }
    private val watchdog=object:Runnable{override fun run(){
        if(!running)return
        if(ota.transferring){handler.postDelayed(this,250);return}
        val now=SystemClock.elapsedRealtime()
        try { if(allowed()){
            if(scanning && now-scanStarted>=12000){
                android.util.Log.d("ECUPRO_BT","SCAN TIMEOUT #$scanAttempts; retry in 3000 ms")
                usageEvent("scan_timeout");stopScan();nextScanAt=now+maxOf(3000L,minOf(15000L,scanAttempts*2000L));status.text="Perangkat belum ditemukan (#$scanAttempts) • ulang otomatis"
            }
            if(gatt==null && !scanning)beginScan()
            if(gatt!=null && !gattReady && now-connectedAt>=20000)gatt?.let{fail(it,"Koneksi timeout ($gattStage)")}
            if(gatt!=null && busy && now-writeStarted>=5000)gatt?.let{fail(it,"Perintah timeout")}
            if(!ota.active && !otaPreparing && gattReady && !original && !ready){
                if(autoRetry.timedOut(now))ecuUnavailable("ECU belum merespons")
                tryAuto()
            }
            if(live && now-lastFrame>3000)status.text="Live • data terakhir, belum ada respons baru"
            if(live && !original && now-lastFrame>=8000){send("HENTI");ecuUnavailable("live data timeout")}
        } } catch(e:Exception) {
            android.util.Log.e("ECUPRO_BT","WATCHDOG error",e)
            stopScan();gatt?.let{fail(it,"Koneksi gagal")};nextScanAt=SystemClock.elapsedRealtime()+5000
        } finally { if(running)handler.postDelayed(this,250) }
    }}
}
