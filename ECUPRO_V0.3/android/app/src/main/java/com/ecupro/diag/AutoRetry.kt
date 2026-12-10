package com.ecupro.diag

/** One AUTO in flight. Monotonic clock; all calls from the main thread. */
internal class AutoRetry(private val delayMs: Long = 2500, private val timeoutMs: Long = 12000) {
    private var due: Long? = null
    private var sentAt: Long? = null
    fun scheduleNow(now: Long) { sentAt = null; due = now }
    fun canSend(now: Long): Boolean = sentAt == null && due?.let { now >= it } == true
    fun sent(now: Long) { due = null; sentAt = now }
    fun inFlight(): Boolean = sentAt != null
    fun timedOut(now: Long): Boolean = sentAt?.let { now - it >= timeoutMs } == true
    fun failed(now: Long) { sentAt = null; due = now + delayMs }
    fun cancel() { sentAt = null; due = null }
}
