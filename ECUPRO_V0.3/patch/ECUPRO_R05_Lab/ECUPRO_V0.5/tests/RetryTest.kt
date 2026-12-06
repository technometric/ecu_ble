package com.ecupro.diag
fun main() {
    val r=AutoRetry()
    check(!r.canSend(0))
    r.scheduleNow(0); check(r.canSend(0)); r.sent(0)
    check(!r.canSend(100)); check(!r.timedOut(11999)); check(r.timedOut(12000))
    r.failed(12000); check(!r.canSend(14499)); check(r.canSend(14500)); r.sent(14500)
    check(!r.canSend(17000)); r.failed(15000); check(!r.canSend(17499)); check(r.canSend(17500))
    repeat(100) { val t=17500L+it*3000; check(r.canSend(t)); r.sent(t); check(!r.canSend(t)); r.failed(t+500) }
    r.cancel(); check(!r.canSend(Long.MAX_VALUE)); check(!r.timedOut(Long.MAX_VALUE))
    r.scheduleNow(500000); check(r.canSend(500000)); r.sent(500000); r.cancel(); check(!r.timedOut(520000))
    println("PASS: initial attempt, retry delay, timeout, 100 successive retries, cancel, reconnect")
}
