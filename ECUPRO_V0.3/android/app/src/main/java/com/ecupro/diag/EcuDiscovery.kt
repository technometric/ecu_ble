package com.ecupro.diag

import android.content.Context
import android.os.SystemClock
import org.json.JSONArray
import org.json.JSONObject
import java.io.File
import java.net.URL
import java.util.UUID
import java.util.Locale
import javax.net.ssl.HttpsURLConnection

/** Only BLE application messages available to the APK; not a K-line bus trace. */
class EcuDiscovery(private val context:Context) {
    private val events=ArrayList<JSONObject>()
    private var began=SystemClock.elapsedRealtime()
    private var unknown:String?=null
    private var overflow=false
    fun reset(){events.clear();unknown=null;overflow=false;began=SystemClock.elapsedRealtime()}
    fun identify(id:String,isKnown:Boolean){unknown=if(isKnown)null else id}
    fun capture(dir:String,bytes:ByteArray){if(bytes.isEmpty()||bytes.size>128||overflow)return;val ms=SystemClock.elapsedRealtime()-began;if(ms>300000||events.size>=160){overflow=true;return};events.add(JSONObject().put("ms",ms).put("dir",dir).put("hex",bytes.joinToString(""){String.format(Locale.US,"%02X",it.toInt() and 255)}))}
    fun snapshot(apk:String,fw:String,revision:Int):JSONObject? {val id=unknown?:return null;if(events.isEmpty())return null;return JSONObject().put("schema",1).put("id",UUID.randomUUID().toString()).put("ecmId",id).put("apk",apk).put("fw",fw).put("dbRevision",revision).put("events",JSONArray(events))}
    private val dir get()=File(context.filesDir,"ecu-discovery-pending").apply{mkdirs()}
    fun enqueue(report:JSONObject){synchronized(lock){val b=report.toString().toByteArray(Charsets.UTF_8);require(b.size<=64*1024){"Log terlalu besar"};require((dir.listFiles()?.count{it.extension=="json"}?:0) < 20){"Antrean log penuh"};val f=File(dir,report.getString("id")+".json");val t=File(dir,f.name+".tmp");t.outputStream().use{it.write(b);it.fd.sync()};require(t.renameTo(f)){"Gagal simpan log"}}}
    private fun post(bytes:ByteArray):Boolean{val c=URL(UpdateCenter.BASE_URL+"ecu-discovery/report").openConnection() as HttpsURLConnection;c.instanceFollowRedirects=false;c.connectTimeout=5000;c.readTimeout=5000;c.requestMethod="POST";c.doOutput=true;c.setRequestProperty("Content-Type","application/json");c.setFixedLengthStreamingMode(bytes.size);try{c.outputStream.use{it.write(bytes)};if(c.responseCode!=200)return false;val ack=c.inputStream.bufferedReader().use{it.readText()};return JSONObject(ack).optBoolean("ok")}finally{c.disconnect()}}
    fun flush(done:((Boolean)->Unit)?=null){
        if(!flushing.compareAndSet(false,true)){done?.invoke(false);return}
        Thread{var ok=true;try{val pending=synchronized(lock){dir.listFiles()?.filter{it.extension=="json"}?.sortedBy{it.lastModified()}?:emptyList()};for(f in pending){try{if(post(f.readBytes())){synchronized(lock){if(!f.delete())ok=false}}else{ok=false;break}}catch(_:Exception){ok=false;break}}}finally{flushing.set(false);done?.invoke(ok)}}.start()
    }
    companion object {private val lock=Any();private val flushing=java.util.concurrent.atomic.AtomicBoolean(false)}
}
