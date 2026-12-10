package com.ecupro.diag
fun main(){val a=AutoRetry();a.scheduleNow(0);check(!a.inFlight());a.sent(0);check(a.inFlight());check(a.timedOut(12000));a.failed(12000);check(!a.inFlight());a.sent(15000);a.cancel();check(!a.inFlight());println("AutoRetry inFlight PASS")}
