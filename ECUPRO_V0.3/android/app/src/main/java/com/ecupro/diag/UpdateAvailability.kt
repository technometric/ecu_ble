package com.ecupro.diag

// No Android dependency. Invalid/missing scanner versions never count as available.
object UpdateAvailability {
    fun newer(remote:String,local:String):Boolean {
        fun parts(s:String):List<Int>? {
            val raw=s.trim().removePrefix("v")
            if(!raw.matches(Regex("[0-9]+(\\.[0-9]+){2}")))return null
            return raw.split('.').map{it.toIntOrNull()?:return null}
        }
        val r=parts(remote)?:return false
        val l=parts(local)?:return false
        for(i in r.indices){val d=r[i].compareTo(l[i]);if(d!=0)return d>0}
        return false
    }
    fun apk(remote:Long,local:Long)=remote>local && local>0
    fun firmware(board:String,remote:String,local:String)=board=="ECUPRO-C3" && newer(remote,local)
}
