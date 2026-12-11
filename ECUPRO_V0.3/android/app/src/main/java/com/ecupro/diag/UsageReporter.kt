package com.ecupro.diag

import android.content.Context
import android.os.SystemClock
import android.util.AtomicFile
import org.json.JSONArray
import org.json.JSONObject
import java.io.File
import java.net.URL
import java.util.UUID
import java.util.concurrent.atomic.AtomicBoolean
import javax.net.ssl.HttpsURLConnection

/** Opt-in, app-scoped pseudonymous diagnostic summaries. No hardware identifiers. */
class UsageReporter(private val context: Context) {
    private val prefs=context.getSharedPreferences("ecupro_usage_v1",Context.MODE_PRIVATE)
    private val dir=File(context.noBackupFilesDir,"usage-pending")
    fun enabled()=prefs.getBoolean("enabled",false)
    fun decided()=prefs.contains("enabled")
    fun id():String=synchronized(lock){prefs.getString("install",null)?:UUID.randomUUID().toString().also{prefs.edit().putString("install",it).commit()}}
    private fun token():String=synchronized(lock){prefs.getString("token",null)?: (UUID.randomUUID().toString()+UUID.randomUUID().toString()).also{prefs.edit().putString("token",it).commit()}}
    fun setEnabled(value:Boolean){synchronized(lock){if(enabled()!=value)consentEpoch.incrementAndGet();prefs.edit().putBoolean("enabled",value).commit();if(!value){dir.listFiles()?.forEach{it.delete()};recent.clear()}}}
    private fun pending()=dir.listFiles()?.filter{it.extension=="json"}?.sortedBy{it.lastModified()}?:emptyList()
    fun record(kind:String,apk:String,fw:String,db:Int,ecm:String?=null,detail:String="",codes:Collection<String> = emptyList(),pages:Int=0){
        if(!enabled())return
        val epoch=consentEpoch.get()
        val at=System.currentTimeMillis();val now=SystemClock.elapsedRealtime()
        val snapshot=codes.filter{it.matches(Regex("[0-9A-Za-z._-]{1,24}"))}.distinct().take(64)
        // Never perform file writes/fsync on the diagnostic/UI thread.
        queue.execute {
            try{synchronized(lock){if(!enabled()||epoch!=consentEpoch.get())return@execute
                val k="$kind|$ecm|$detail"
                val cooldown=if(kind=="app_open")300_000L else if(kind=="ecu_error"||kind=="connection_error"||kind=="scan_timeout")60_000L else 0L
                if(cooldown>0 && recent[k]?.let{now-it<cooldown}==true)return@execute
                if(recent.size>=128)recent.clear();if(cooldown>0)recent[k]=now
                val event=JSONObject().put("id",UUID.randomUUID().toString()).put("at",at).put("kind",kind).put("apk",apk).put("fw",fw).put("db",db).put("ecm",ecm?.takeIf{it.matches(Regex("[A-F0-9]{10}"))}?:JSONObject.NULL).put("detail",detail).put("codes",JSONArray(snapshot)).put("pages",pages)
                dir.mkdirs();val old=pending();if(old.size>=200)old.take(old.size-199).forEach{it.delete()}
                val file=AtomicFile(File(dir,event.getString("id")+".json"));val out=file.startWrite();try{out.write(event.toString().toByteArray(Charsets.UTF_8));file.finishWrite(out)}catch(e:Exception){file.failWrite(out);throw e}
            }}catch(e:Exception){android.util.Log.w("ECUPRO_USAGE","Queue unavailable",e)}
        }
    }
    fun flush(){if(!enabled()||!flushing.compareAndSet(false,true))return
        val epoch=consentEpoch.get()
        Thread{try{
            if(!EcuDatabase(context).online())return@Thread
            // One batch per invocation; errors stay queued. Server acknowledges duplicates.
            val batch=synchronized(lock){if(!enabled())return@Thread;pending().take(40).map{it to JSONObject(it.readText())}}
            if(batch.isEmpty())return@Thread
            val payload=JSONObject().put("schema",1).put("install",id()).put("token",token()).put("events",JSONArray(batch.map{it.second})).toString().toByteArray(Charsets.UTF_8)
            if(!enabled()||epoch!=consentEpoch.get())return@Thread
            val c=URL(UpdateCenter.BASE_URL+"usage/report").openConnection() as HttpsURLConnection
            c.instanceFollowRedirects=false;c.connectTimeout=5000;c.readTimeout=5000;c.requestMethod="POST";c.doOutput=true;c.setRequestProperty("Content-Type","application/json");c.setFixedLengthStreamingMode(payload.size)
            try{c.outputStream.use{it.write(payload)};if(c.responseCode==200&&JSONObject(c.inputStream.bufferedReader().use{it.readText()}).optBoolean("ok")){synchronized(lock){batch.forEach{it.first.delete()}}}}finally{c.disconnect()}
        }catch(e:Exception){android.util.Log.d("ECUPRO_USAGE","Upload deferred",e)}finally{flushing.set(false)}}.start()
    }
    companion object {private val lock=Any();private val flushing=AtomicBoolean(false);private val recent=linkedMapOf<String,Long>();private val consentEpoch=java.util.concurrent.atomic.AtomicLong(0);private val queue=java.util.concurrent.ThreadPoolExecutor(1,1,0L,java.util.concurrent.TimeUnit.MILLISECONDS,java.util.concurrent.ArrayBlockingQueue<Runnable>(128),java.util.concurrent.ThreadPoolExecutor.DiscardPolicy())}
}
