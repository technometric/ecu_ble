package com.ecupro.diag

import android.animation.ValueAnimator
import android.app.Activity
import android.app.AlertDialog
import android.content.res.ColorStateList
import android.graphics.*
import android.graphics.drawable.Drawable
import android.graphics.drawable.GradientDrawable
import android.graphics.drawable.RippleDrawable
import android.graphics.drawable.StateListDrawable
import android.os.Build
import android.text.Editable
import android.text.TextWatcher
import android.text.TextUtils
import android.view.Gravity
import android.view.View
import android.view.ViewGroup
import android.view.animation.DecelerateInterpolator
import android.widget.*
import java.util.Locale
import kotlin.math.*

/** Presentation only. The TextViews returned to MainActivity retain the original
 * formatted decoder values for receipt printing and existing diagnostic logic. */
internal class DashboardSkin(private val a: Activity, private val top: LinearLayout, private val grid: GridLayout) {
    private val prefs = a.getSharedPreferences("ecupro_dashboard", android.content.Context.MODE_PRIVATE)
    private var dark = prefs.getBoolean("dark", true)
    private val scroll = a.findViewById<ScrollView>(R.id.parameter_scroll)
    private val panel = a.findViewById<View>(R.id.diagnostic_content)
    private val cards = linkedMapOf<String, MetricCard>()
    private val lower = arrayListOf<MetricCard>()
    private lateinit var gauge: RpmDial
    private lateinit var rpm: TextView
    private lateinit var tp: TextView
    private val flagKeys = setOf("bas", "ssw", "starter", "pump", "fan")
    // Display ranges, NOT diagnostic thresholds or percentages of sensor health.
    private val ranges = mapOf("battery_v" to (0.0 to 16.0), "ect_c" to (-40.0 to 150.0), "iat_c" to (-40.0 to 120.0),
        "speed_raw" to (0.0 to 255.0), "o2" to (0.0 to 5.0), "fuel_trim_ratio" to (0.0 to 2.0),
        "afr_est" to (0.0 to 30.0), "map_raw" to (0.0 to 255.0), "injection_ms" to (0.0 to 25.0), "ignition_deg" to (-64.0 to 64.0),
        "ap1_deg" to (0.0 to 127.5), "ap2_deg" to (0.0 to 127.5), "tp1_deg" to (0.0 to 127.5), "tp2_deg" to (0.0 to 127.5))
    private fun range(key: String) = ranges[key] ?: if (key.endsWith("_v")) (0.0 to 5.0) else null
    private val short = mapOf("battery_v" to "Battery Voltage", "ect_c" to "Engine Temperature", "speed_raw" to "Vehicle Speed", "o2" to "O2 Sensor", "o2_v" to "O2 Sensor Voltage", "fuel_trim_ratio" to "Short Term Fuel Trim", "afr_est" to "Air Fuel Ratio", "tps_v" to "TPS Voltage", "ect_v" to "ECT Voltage", "iat_v" to "IAT Voltage", "map_v" to "MAP Voltage", "iat_c" to "Intake Air Temp")
    private fun dp(n: Int) = (n * a.resources.displayMetrics.density + 0.5f).toInt()
    private fun c(hex: String) = Color.parseColor(hex)
    private val ink get() = c(if (dark) "#F2F7FF" else "#171D4B")
    private val muted get() = c(if (dark) "#B8CBE8" else "#4D5675")
    private val accent get() = c(if (dark) "#26D9F7" else "#6940D9")
    private val track get() = c(if (dark) "#354966" else "#D6DAEA")
    private val edge get() = c(if (dark) "#527FB5" else "#D8DCEF")
    private fun fill(radius: Int, first: Int, last: Int = first, stroke: Int? = null) = GradientDrawable(GradientDrawable.Orientation.TL_BR, intArrayOf(first,last)).apply {
        cornerRadius = dp(radius).toFloat(); if(stroke != null) setStroke(dp(1), stroke)
    }
    // Layered native glass, beveled edges and localized reflections. No live blur.
    private fun cardBg(color: Int = accent, primary: Boolean = false, header: Boolean = false): Drawable =
        GlassSurface(dp(10).toFloat(), dark || header, color, primary, header)
    private fun buttonStyle(button: Button, key: String, primary: Boolean) {
        val fg=if(primary)Color.WHITE else ink
        val disabled=muted
        button.background=StateListDrawable().apply {
            addState(intArrayOf(-android.R.attr.state_enabled),fill(10,track,track,edge))
            addState(intArrayOf(),RippleDrawable(ColorStateList.valueOf(0x33FFFFFF),cardBg(accent,primary),null))
        }
        button.setTextColor(ColorStateList(arrayOf(intArrayOf(-android.R.attr.state_enabled),intArrayOf()),intArrayOf(disabled,fg)))
        button.textSize=11f; button.setTypeface(Typeface.DEFAULT,Typeface.BOLD)
        button.minWidth=0;button.minimumWidth=0;button.minHeight=0;button.minimumHeight=0
        button.includeFontPadding=false;button.isSingleLine=true
        button.gravity=Gravity.START or Gravity.CENTER_VERTICAL
        button.letterSpacing=0f
        button.stateListAnimator=null
        val iconKey=if(key=="play" && button.text.toString().startsWith("Stop",true)) "stop" else key
        val icon=IconDrawable(iconKey,fg).apply{setBounds(0,0,dp(18),dp(18))}
        button.compoundDrawablePadding=dp(5)
        button.setCompoundDrawablesRelative(icon,null,null,null)
        button.compoundDrawableTintList=ColorStateList(arrayOf(intArrayOf(-android.R.attr.state_enabled),intArrayOf()),intArrayOf(disabled,fg))
        centerButton(button)
    }
    private fun centerButton(button: Button) {
        if(button.width<=0)return
        val iconWidth=button.compoundDrawablesRelative[0]?.bounds?.width()?:0
        val label=button.transformationMethod?.getTransformation(button.text,button)?:button.text
        // START gravity with balanced padding centers icon + gap + label, not the label alone.
        val group=ceil(button.paint.measureText(label.toString())).toInt()+iconWidth+button.compoundDrawablePadding+2
        val pad=max(dp(4),(button.width-group)/2)
        if(button.paddingStart!=pad || button.paddingEnd!=pad || button.paddingTop!=0 || button.paddingBottom!=0)
            button.setPaddingRelative(pad,0,pad,0)
    }
    private fun text(size: Float, bold: Boolean = false) = TextView(a).apply {
        textSize = size; includeFontPadding = false; maxLines = 1; ellipsize = TextUtils.TruncateAt.END
        if(bold) setTypeface(Typeface.DEFAULT, Typeface.BOLD)
    }
    private fun observe(view: TextView, changed: (String)->Unit) {
        view.addTextChangedListener(object: TextWatcher {
            override fun beforeTextChanged(s: CharSequence?, start: Int, count: Int, after: Int) {}
            override fun onTextChanged(s: CharSequence?, start: Int, before: Int, count: Int) { changed(s?.toString() ?: "—") }
            override fun afterTextChanged(s: Editable?) {}
        })
    }
    private fun number(s: String): Double? = s.substringBefore(' ').toDoubleOrNull()?.takeIf { it.isFinite() }
    init {
        grid.useDefaultMargins = false
        scroll.addOnLayoutChangeListener { _,_,t,_,b,_,ot,_,ob -> if(b-t != ob-ot) fitRows() }
        panel.addOnLayoutChangeListener { _,l,t,r,b,ol,ot,or,ob ->
            if(b-t != ob-ot || r-l != or-ol) fitTop()
        }
        for((id,key) in listOf(R.id.live to "play",R.id.dtc to "engine",R.id.print_receipt to "print")) {
            val button=a.findViewById<Button>(id)
            button.addOnLayoutChangeListener { _,_,_,_,_,_,_,_,_ -> centerButton(button) }
            observe(button) { buttonStyle(button,key,id==R.id.live) }
        }
        applyTheme()
    }
    fun chooseTheme() {
        AlertDialog.Builder(a).setTitle("Dashboard theme")
            .setSingleChoiceItems(arrayOf("Dark • Blue Glass", "Light • Clean"), if(dark) 0 else 1) { d, i ->
                dark = i==0; prefs.edit().putBoolean("dark",dark).apply(); applyTheme(); d.dismiss()
            }.setNegativeButton("Cancel",null).show()
    }
    fun reset() {
        if(::gauge.isInitialized) gauge.dispose()
        top.removeAllViews(); grid.removeAllViews(); cards.clear(); lower.clear()
        gauge = RpmDial(a); gauge.setDark(dark)
        top.addView(gauge, LinearLayout.LayoutParams(0,ViewGroup.LayoutParams.MATCH_PARENT,1f).apply { marginEnd=dp(3) })
        val side = LinearLayout(a).apply { orientation=LinearLayout.VERTICAL }
        top.addView(side,LinearLayout.LayoutParams(0,ViewGroup.LayoutParams.MATCH_PARENT,1f).apply { marginStart=dp(3) })
        for((key,label) in listOf("mode" to "Mode", "battery_v" to "Battery Voltage", "ect_c" to "Engine Temperature")) {
            val card=MetricCard(key,label,true);cards[key]=card
            side.addView(card.root,LinearLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT,0,1f).apply { topMargin=dp(2);bottomMargin=dp(2) })
        }
        rpm = text(16f).apply { text="—" }; tp = text(16f).apply { text="—" }
        observe(rpm) { gauge.setRpm(number(it)) }; observe(tp) { gauge.setThrottle(number(it)) }
        fitTop()
    }
    @Suppress("UNUSED_PARAMETER")
    fun cell(key: String, label: String, major: Boolean): TextView {
        if(key=="rpm") return rpm
        if(key=="tps_deg") return tp
        cards[key]?.let { return it.value }
        val card=MetricCard(key,label,false); cards[key]=card;lower.add(card)
        grid.addView(card.root, rowParams(CellSlot(lower.lastIndex/2,lower.lastIndex%2,1),dp(48)))
        fitTop();fitRows();return card.value
    }
    private fun fitTop() {
        if(panel.height<=0 || panel.width<=0)return
        // Reserve vertical space for parameter rows, actions and section title.
        val rows=(lower.size+1)/2
        val reserve=max(dp(136),panel.height-dp(65)-rows*dp(49))
        val target=min(reserve,min(dp(210), min(panel.width/2, max(dp(136),(panel.height*0.38f).toInt()))))
        if(top.layoutParams.height!=target){top.layoutParams=top.layoutParams.apply{height=target}}
    }
    private fun rowParams(slot: CellSlot, h: Int): GridLayout.LayoutParams {
        return GridLayout.LayoutParams(GridLayout.spec(slot.row), GridLayout.spec(slot.col,slot.span,GridLayout.FILL,slot.span.toFloat())).apply {
            width=0;height=h;setMargins(dp(2),dp(2),dp(2),dp(2))
        }
    }
    private fun fitRows() {
        if(lower.isEmpty())return
        val rows=(lower.size+1)/2
        val height=if(scroll.height>0)(scroll.height/rows-dp(4)).coerceIn(dp(46),dp(76)) else dp(48)
        // Prefer the last numeric sensor for the full-width slot. Never stretch switches.
        // All-switch odd grids retain one half-width slot rather than inventing a reading.
        val slots=parameterSlots(lower.map { it.key !in flagKeys && range(it.key)!=null })
        lower.forEachIndexed { i, card ->
            val p=card.root.layoutParams as GridLayout.LayoutParams
            val wanted=rowParams(slots[i],height)
            if(p.height!=height || p.columnSpec!=wanted.columnSpec || p.rowSpec!=wanted.rowSpec) card.root.layoutParams=wanted
        }
    }
    private fun applyTheme() {
        a.findViewById<View>(R.id.root).background=DashboardBackdrop(dark)
        a.findViewById<View>(R.id.header).background=cardBg(c("#4FAEFF"),header=true)
        a.findViewById<TextView>(R.id.parameter_heading).apply {
            setTextColor(if(dark) c("#E9F6FF") else c("#34336D"));compoundDrawablePadding=dp(4)
            setCompoundDrawablesRelative(IconDrawable("wave",accent).apply{setBounds(0,0,dp(18),dp(16))},null,null,null)
        }
        a.findViewById<View>(R.id.parameter_rule).background=fill(1,accent,Color.TRANSPARENT)
        a.findViewById<TextView>(R.id.search_title).setTextColor(ink)
        a.findViewById<TextView>(R.id.search_hint).setTextColor(muted)
        a.findViewById<ImageButton>(R.id.usage_settings).apply {
            background=cardBg(c("#75ADFF"),header=true);setImageDrawable(IconDrawable("settings",Color.WHITE));scaleType=ImageView.ScaleType.FIT_CENTER
        }
        a.findViewById<ImageButton>(R.id.check_update).background=cardBg(c("#75ADFF"),header=true)
        for((id,key) in listOf(R.id.live to "play",R.id.dtc to "engine",R.id.print_receipt to "print"))
            buttonStyle(a.findViewById<Button>(id),key,id==R.id.live)
        if(::gauge.isInitialized)gauge.setDark(dark)
        cards.values.forEach { it.style() }
    }
    private fun iconColor(key: String) = when(key){"battery_v"->c(if(dark)"#42FF9B" else "#008545");"ect_c","ect_v","iat_c","iat_v"->c(if(dark)"#FF83A9" else "#C33C55");"afr_est"->c(if(dark)"#FF9C86" else "#B74B36");else->accent}
    private inner class MetricCard(val key: String, private val label: String, private val major: Boolean) {
        val root=LinearLayout(a).apply{orientation=LinearLayout.HORIZONTAL;gravity=Gravity.CENTER_VERTICAL;setPadding(dp(5),dp(3),dp(5),dp(3));clipToPadding=false}
        private val icon=ImageView(a)
        private val column=LinearLayout(a).apply{orientation=LinearLayout.VERTICAL;gravity=Gravity.CENTER_VERTICAL}
        private val title=text(if(major)10f else 10f).apply{text=short[key]?:label}
        val value=text(if(major)19f else 15f,true).apply{text="—"}
        private val bar=if(range(key)!=null) GlassMeter(a) else null
        private val indicator=if(key in flagKeys) SwitchIndicator(a) else null
        init {
            root.addView(icon,LinearLayout.LayoutParams(dp(30),dp(30)).apply{marginEnd=dp(6)})
            icon.setPadding(dp(5),dp(5),dp(5),dp(5));icon.scaleType=ImageView.ScaleType.FIT_CENTER
            if(Build.VERSION.SDK_INT>=26) {
                value.setAutoSizeTextTypeUniformWithConfiguration(12,if(major)19 else 15,1,android.util.TypedValue.COMPLEX_UNIT_SP)
            }
            root.addView(column,LinearLayout.LayoutParams(0,ViewGroup.LayoutParams.MATCH_PARENT,1f))
            column.addView(title,LinearLayout.LayoutParams(-1,-2));column.addView(value,LinearLayout.LayoutParams(-1,-2))
            bar?.let { column.addView(it,LinearLayout.LayoutParams(-1,dp(6)).apply{topMargin=dp(2)}) }
            indicator?.let { root.addView(it,LinearLayout.LayoutParams(dp(34),dp(20)).apply{marginStart=dp(3)}) }
            root.isClickable=false;root.isFocusable=false;icon.importantForAccessibility=View.IMPORTANT_FOR_ACCESSIBILITY_NO
            observe(value) { update(it) };style()
        }
        fun style() {
            root.background=cardBg(if(major)iconColor(key) else accent);title.setTextColor(muted);value.setTextColor(ink)
            icon.background=GlassSurface(dp(7).toFloat(),dark,iconColor(key),false,false)
            icon.setImageDrawable(IconDrawable(key,iconColor(key)))
            bar?.setPalette(track,if(major)iconColor(key) else accent,dark)
            indicator?.setPalette(track,c(if(dark)"#19D778" else "#0BAF65"))
            update(value.text.toString())
        }
        private fun update(s: String) {
            val r=range(key); val n=number(s)
            if(r!=null&&bar!=null){
                val progress=if(n==null)0 else (((n-r.first)/(r.second-r.first)).coerceIn(0.0,1.0)*1000).roundToInt()
                bar.setProgress(progress,n!=null && root.isShown)
                bar.alpha=if(n==null)0.35f else 1f
                bar.contentDescription="Display range ${r.first} to ${r.second}; not a health score"
            }
            indicator?.setState(when(s.uppercase(Locale.US)){"ON"->true;"OFF"->false;else->null})
            root.contentDescription="$label: $s"
        }
    }
}


/** Pure grid planner; returned slots use original card indices. */
private data class CellSlot(val row:Int,val col:Int,val span:Int)
private fun parameterSlots(numeric: List<Boolean>): List<CellSlot> {
    val full=if(numeric.size%2==1) numeric.indexOfLast { it } else -1
    val order=numeric.indices.filter { it!=full }.toMutableList()
    if(full>=0) order.add(full-full%2,full)
    val result=MutableList(numeric.size){CellSlot(0,0,1)}
    var row=0; var col=0
    for(i in order){
        if(i==full){
            check(col==0); result[i]=CellSlot(row,0,2); row++
        } else {
            result[i]=CellSlot(row,col,1); col++
            if(col==2){row++;col=0}
        }
    }
    return result
}

/** Glass effect built from cached shaders; no background screenshot or live blur. */
private class GlassSurface(private val radius:Float,private val dark:Boolean,private val accent:Int,
                           private val primary:Boolean=false,private val header:Boolean=false):Drawable(){
    private val p=Paint(Paint.ANTI_ALIAS_FLAG);private val r=RectF();private val shape=Path();private val shine=Path()
    private var base:Shader?=null;private var glow:Shader?=null;private var reflection:Shader?=null;private var border:Shader?=null
    private var opacity=255
    override fun onBoundsChange(b:Rect){
        super.onBoundsChange(b);r.set(b.left+0.7f,b.top+0.7f,b.right-0.7f,b.bottom-0.7f)
        if(r.width()<=0||r.height()<=0)return
        shape.reset();shape.addRoundRect(r,radius,radius,Path.Direction.CW)
        val colors=when{
            primary && dark -> intArrayOf(0xFF669DFF.toInt(),0xFF1644CB.toInt(),0xFF2826AA.toInt(),0xFF7428C7.toInt())
            primary -> intArrayOf(0xFF9A88F3.toInt(),0xFF6452D5.toInt(),0xFF3C2F9B.toInt(),0xFF5A40B7.toInt())
            dark -> intArrayOf(0xFF39618D.toInt(),0xFF163457.toInt(),0xFF0B1C33.toInt(),0xFF112944.toInt())
            else -> intArrayOf(0xFFFFFFFF.toInt(),0xFFF7F9FF.toInt(),0xFFE7EDF8.toInt(),0xFFF7F8FF.toInt())
        }
        base=LinearGradient(r.left,r.top,r.right*0.75f+r.left*0.25f,r.bottom,colors,floatArrayOf(0f,.23f,.70f,1f),Shader.TileMode.CLAMP)
        glow=RadialGradient(r.left+r.width()*.82f,r.bottom+r.height()*.15f,max(r.width(),r.height())*.65f,
            intArrayOf((accent and 0x00FFFFFF) or (if(dark)0x50000000 else 0x18000000),Color.TRANSPARENT),null,Shader.TileMode.CLAMP)
        reflection=LinearGradient(r.left,r.top,r.left,r.top+r.height()*.62f,
            intArrayOf(if(dark)0x50FFFFFF else 0xDDFFFFFF.toInt(),0x10FFFFFF,Color.TRANSPARENT),floatArrayOf(0f,.25f,1f),Shader.TileMode.CLAMP)
        border=LinearGradient(r.left,r.top,r.right,r.bottom,
            if(dark)intArrayOf(0xFFD0E8FF.toInt(),0xFF5984BE.toInt(),0xFF375A87.toInt(),accent,0xFF98C7FF.toInt())
            else intArrayOf(Color.WHITE,0xFFC8D2EB.toInt(),0xFFBDC6E3.toInt(),0xFFEDF3FF.toInt(),Color.WHITE),
            floatArrayOf(0f,.18f,.55f,.85f,1f),Shader.TileMode.CLAMP)
        shine.reset();shine.moveTo(r.left,r.top);shine.lineTo(r.right,r.top);shine.lineTo(r.right,r.top+r.height()*.26f)
        shine.cubicTo(r.left+r.width()*.75f,r.top+r.height()*.51f,r.left+r.width()*.27f,r.top+r.height()*.30f,r.left,r.top+r.height()*.56f);shine.close()
    }
    override fun draw(canvas:Canvas){
        if(r.width()<=0||r.height()<=0)return
        p.style=Paint.Style.FILL;p.alpha=opacity;p.shader=base;canvas.drawPath(shape,p)
        p.shader=glow;canvas.drawPath(shape,p)
        canvas.save();canvas.clipPath(shape);p.shader=reflection;canvas.drawPath(shine,p);canvas.restore()
        p.style=Paint.Style.STROKE;p.strokeWidth=max(1.2f,radius*.12f);p.shader=border;canvas.drawPath(shape,p)
        p.shader=null;p.color=if(dark)0x20FFFFFF else 0x60FFFFFF;p.strokeWidth=.8f
        val inset=max(2f,radius*.16f);val rr=RectF(r.left+inset,r.top+inset,r.right-inset,r.bottom-inset)
        if(rr.width()>0&&rr.height()>0)canvas.drawRoundRect(rr,max(1f,radius-inset),max(1f,radius-inset),p)
        if(header){p.style=Paint.Style.FILL;p.color=0xFF5EDFFF.toInt();p.alpha=opacity;canvas.drawRoundRect(r.left+radius,r.bottom-2f,r.left+r.width()*.46f,r.bottom-.7f,1f,1f,p)}
        p.shader=null;p.style=Paint.Style.FILL
    }
    override fun setAlpha(alpha:Int){opacity=alpha;invalidateSelf()}
    override fun setColorFilter(filter:ColorFilter?){p.colorFilter=filter;invalidateSelf()}
    @Suppress("DEPRECATION") override fun getOpacity()=PixelFormat.TRANSLUCENT
}

/** Subtle blue reflections behind the real, independently rendered live controls. */
private class DashboardBackdrop(private val dark:Boolean):Drawable(){
    private val p=Paint(Paint.ANTI_ALIAS_FLAG);private val curve=Path();private var base:Shader?=null;private var glow:Shader?=null;private var line:Shader?=null
    override fun onBoundsChange(b:Rect){
        super.onBoundsChange(b);if(b.width()<=0||b.height()<=0)return
        val l=b.left.toFloat();val t=b.top.toFloat();val w=b.width().toFloat();val h=b.height().toFloat()
        base=LinearGradient(l,t,l+w,t+h,if(dark)intArrayOf(0xFF07101F.toInt(),0xFF071B32.toInt(),0xFF060E1B.toInt()) else intArrayOf(0xFFF6F7FF.toInt(),0xFFE8EDFA.toInt(),0xFFF5F7FF.toInt()),null,Shader.TileMode.CLAMP)
        glow=RadialGradient(l+w*.1f,t+h*.24f,max(w,h)*.52f,if(dark)intArrayOf(0x504389E9,Color.TRANSPARENT) else intArrayOf(0x20A7B5EA,Color.TRANSPARENT),null,Shader.TileMode.CLAMP)
        curve.reset();curve.moveTo(l-w*.1f,t+h*.98f);curve.cubicTo(l+w*.36f,t+h*.78f,l+w*.68f,t+h*1.04f,l+w*1.1f,t+h*.88f)
        line=LinearGradient(l,t,l+w,t,if(dark)intArrayOf(0x0048C7FF,0x803A9FFF.toInt(),0x905B42F0.toInt(),0x0037D8FF) else intArrayOf(0x00858CF0,0x50858CF0,0x0048C7FF),null,Shader.TileMode.CLAMP)
    }
    override fun draw(c:Canvas){p.style=Paint.Style.FILL;p.shader=base;c.drawRect(bounds,p);p.shader=glow;c.drawRect(bounds,p);p.style=Paint.Style.STROKE;p.shader=line;p.strokeWidth=3f;c.drawPath(curve,p);p.shader=null}
    override fun setAlpha(alpha:Int){p.alpha=alpha;invalidateSelf()}
    override fun setColorFilter(filter:ColorFilter?){p.colorFilter=filter;invalidateSelf()}
    @Suppress("DEPRECATION") override fun getOpacity()=PixelFormat.OPAQUE
}

/** Rounded display-range bar; values are not a battery charge or sensor-health score. */
private class GlassMeter(context:android.content.Context):View(context){
    private val p=Paint(Paint.ANTI_ALIAS_FLAG);private val rect=RectF();private var shown=0f;private var target=0
    private var track=Color.GRAY;private var tint=Color.CYAN;private var dark=true;private var anim:ValueAnimator?=null
    init{importantForAccessibility=IMPORTANT_FOR_ACCESSIBILITY_NO}
    fun setPalette(t:Int,c:Int,d:Boolean){track=t;tint=c;dark=d;invalidate()}
    fun setProgress(v:Int,animate:Boolean){
        val n=v.coerceIn(0,1000);if(n==target){if(!animate&&shown!=n/1000f){anim?.cancel();shown=n/1000f;invalidate()};return}
        target=n;anim?.cancel();val end=n/1000f
        if(!animate||(Build.VERSION.SDK_INT>=26&&!ValueAnimator.areAnimatorsEnabled())){shown=end;invalidate();return}
        anim=ValueAnimator.ofFloat(shown,end).apply{duration=120;interpolator=DecelerateInterpolator();addUpdateListener{shown=it.animatedValue as Float;invalidate()};start()}
    }
    override fun onDetachedFromWindow(){anim?.cancel();anim=null;shown=target/1000f;super.onDetachedFromWindow()}
    override fun onDraw(c:Canvas){
        val w=width.toFloat();val h=height.toFloat();if(w<2||h<2)return
        val rad=h/2f;rect.set(.5f,.5f,w-.5f,h-.5f);p.style=Paint.Style.FILL;p.shader=null;p.color=track;c.drawRoundRect(rect,rad,rad,p)
        p.style=Paint.Style.STROKE;p.strokeWidth=.8f;p.color=if(dark)0xFF6E8CA9.toInt() else 0xFFBFCBE4.toInt();c.drawRoundRect(rect,rad,rad,p)
        if(shown>0f){rect.right=(w-.5f)*shown+.5f;p.style=Paint.Style.FILL;p.shader=LinearGradient(0f,0f,0f,h,intArrayOf(mixColor(tint,Color.WHITE,.48f),tint,mixColor(tint,Color.BLACK,.14f)),null,Shader.TileMode.CLAMP);c.drawRoundRect(rect,rad,rad,p);p.shader=null}
    }
}
private fun mixColor(a:Int,b:Int,f:Float):Int=Color.rgb((Color.red(a)*(1-f)+Color.red(b)*f).roundToInt(),(Color.green(a)*(1-f)+Color.green(b)*f).roundToInt(),(Color.blue(a)*(1-f)+Color.blue(b)*f).roundToInt())

/** Passive Cupertino-style status indicator; never an actuator control. */
private class SwitchIndicator(context: android.content.Context): View(context){
    private val p=Paint(Paint.ANTI_ALIAS_FLAG);private val rect=RectF();private var state:Boolean?=null
    private var off=0;private var on=0
    init{isClickable=false;isFocusable=false;importantForAccessibility=IMPORTANT_FOR_ACCESSIBILITY_NO}
    fun setPalette(o:Int,n:Int){off=o;on=n;invalidate()}
    fun setState(v:Boolean?){if(state!=v){state=v;invalidate()}}
    override fun onDraw(canvas:Canvas){
        val h=height.toFloat();val w=width.toFloat();if(h<2||w<2)return
        val col=if(state==true)on else off;rect.set(.6f,.6f,w-.6f,h-.6f);p.style=Paint.Style.FILL
        p.shader=LinearGradient(0f,0f,0f,h,intArrayOf(mixColor(col,Color.WHITE,.27f),col,mixColor(col,Color.BLACK,.22f)),null,Shader.TileMode.CLAMP);canvas.drawRoundRect(rect,h/2,h/2,p);p.shader=null
        p.style=Paint.Style.STROKE;p.strokeWidth=.8f;p.color=0x80FFFFFF.toInt();canvas.drawRoundRect(rect,h/2,h/2,p);p.style=Paint.Style.FILL
        if(state!=null){val x=if(state==true)w-h/2 else h/2;val radius=h*.38f;p.color=0x40000000;canvas.drawCircle(x,h/2+1f,radius,p)
            p.shader=LinearGradient(x,h*.10f,x,h*.9f,Color.WHITE,0xFFD9E5F3.toInt(),Shader.TileMode.CLAMP);canvas.drawCircle(x,h/2,radius,p);p.shader=null}
    }
}


/** Native resolution-independent dial. Digital text uses the actual RPM, needle
 * is clamped to the visual scale only. Missing input stays unknown, not zero. */
private class RpmDial(context: android.content.Context): View(context){
    private val p=Paint(Paint.ANTI_ALIAS_FLAG or Paint.FILTER_BITMAP_FLAG);private val oval=RectF();private var dark=true
    private var shown=0f;private var target:Double?=null;private var throttle:Double?=null;private var anim:ValueAnimator?=null
    private var face:Bitmap?=null;private val needle=Path()
    private val fg get()=if(dark)0xFFF5F8FF.toInt() else 0xFF17244C.toInt()
    private val soft get()=if(dark)0xFFBDD9F6.toInt() else 0xFF53658D.toInt()
    private val cyan get()=if(dark)0xFF62DFFF.toInt() else 0xFF6546C7.toInt()
    init{setLayerType(LAYER_TYPE_SOFTWARE,null);importantForAccessibility=IMPORTANT_FOR_ACCESSIBILITY_YES;describe()}
    fun setDark(value:Boolean){if(dark!=value||face==null){dark=value;face=null;invalidate()}}
    fun setThrottle(v:Double?){throttle=v;describe();invalidate()}
    fun setRpm(v:Double?){
        if(target==v)return;target=v;anim?.cancel();describe()
        val end=(v?:0.0).coerceIn(0.0,12000.0).toFloat()
        if(v==null||!isShown||(Build.VERSION.SDK_INT>=26&&!ValueAnimator.areAnimatorsEnabled())){shown=end;invalidate();return}
        anim=ValueAnimator.ofFloat(shown,end).apply{duration=160;interpolator=DecelerateInterpolator();addUpdateListener{shown=it.animatedValue as Float;invalidate()};start()}
    }
    fun dispose(){anim?.cancel();anim=null;shown=(target?:0.0).coerceIn(0.0,12000.0).toFloat()}
    override fun onDetachedFromWindow(){dispose();face=null;super.onDetachedFromWindow()}
    override fun onSizeChanged(w:Int,h:Int,ow:Int,oh:Int){super.onSizeChanged(w,h,ow,oh);face=null}
    private fun describe(){contentDescription="RPM ${target?.let{String.format(Locale.US,"%.0f",it)}?:"unavailable"}, throttle ${throttle?.let{String.format(Locale.US,"%.1f degrees",it)}?:"unavailable"}"}
    private fun point(r:Float,angle:Double)=Pair(100f+r*cos(angle).toFloat(),100f+r*sin(angle).toFloat())
    private fun text(c:Canvas,s:String,x:Float,y:Float,size:Float,color:Int,bold:Boolean=false){p.shader=null;p.style=Paint.Style.FILL;p.color=color;p.textAlign=Paint.Align.CENTER;p.textSize=size;p.typeface=if(bold)Typeface.create("sans-serif-condensed",Typeface.BOLD) else Typeface.DEFAULT;c.drawText(s,x,y,p)}
    private fun circle(c:Canvas,r:Float,shader:Shader){p.style=Paint.Style.FILL;p.shader=shader;c.drawCircle(100f,100f,r,p);p.shader=null}
    private fun ring(c:Canvas,r:Float,w:Float,shader:Shader){p.style=Paint.Style.STROKE;p.strokeWidth=w;p.shader=shader;c.drawCircle(100f,100f,r,p);p.shader=null}
    private fun buildFace(pixels:Int):Bitmap{
        val b=Bitmap.createBitmap(pixels,pixels,Bitmap.Config.ARGB_8888);val c=Canvas(b);c.scale(pixels/200f,pixels/200f)
        circle(c,99f,RadialGradient(100f,100f,99f,intArrayOf(Color.TRANSPARENT,if(dark)0x88335DFF.toInt() else 0x2291A4E6,Color.TRANSPARENT),floatArrayOf(0f,.91f,1f),Shader.TileMode.CLAMP))
        circle(c,95f,LinearGradient(24f,7f,167f,194f,if(dark)intArrayOf(0xFFE4F5FF.toInt(),0xFF5488D6.toInt(),0xFF162B54.toInt(),0xFF6580C2.toInt(),0xFF111C3C.toInt()) else intArrayOf(Color.WHITE,0xFFB9C6E8.toInt(),0xFF8493C0.toInt(),Color.WHITE,0xFFCCD7EF.toInt()),null,Shader.TileMode.CLAMP))
        circle(c,90f,RadialGradient(100f,96f,96f,if(dark)intArrayOf(0xFF061122.toInt(),0xFF102746.toInt(),0xFF050E20.toInt()) else intArrayOf(Color.WHITE,0xFFF8FAFF.toInt(),0xFFE2E8F7.toInt()),null,Shader.TileMode.CLAMP))
        ring(c,93f,1.6f,LinearGradient(20f,20f,180f,180f,intArrayOf(0xFFE2F4FF.toInt(),0xFF4C73B0.toInt(),0xFF96DFFF.toInt(),0xFF31436B.toInt()),null,Shader.TileMode.CLAMP))
        val rimColors=if(dark)intArrayOf(0xFF0E2445.toInt(),0xFF275D8A.toInt(),0xFF42DBFF.toInt(),0xFF2479FF.toInt(),0xFFB171FF.toInt(),0xFFFF3B6B.toInt(),0xFF0E2445.toInt()) else intArrayOf(0xFFB9C7E6.toInt(),0xFFA9BCF6.toInt(),0xFF81B9F6.toInt(),0xFF9AA2ED.toInt(),0xFFB6A1E9.toInt(),0xFFE87591.toInt(),0xFFB9C7E6.toInt())
        val sweep=SweepGradient(100f,100f,rimColors,floatArrayOf(0f,.16f,.37f,.58f,.80f,.91f,1f));val matrix=Matrix();matrix.setRotate(90f,100f,100f);sweep.setLocalMatrix(matrix)
        ring(c,88f,4f,sweep)
        // Backlit scale follows needle angle; red segment is styling, not engine-specific limit.
        oval.set(15f,15f,185f,185f);p.style=Paint.Style.STROKE;p.strokeWidth=2.8f;p.strokeCap=Paint.Cap.BUTT
        p.shader=LinearGradient(18f,100f,182f,100f,intArrayOf(0xFF28D6FF.toInt(),0xFF3568FB.toInt(),0xFFB56BFF.toInt()),null,Shader.TileMode.CLAMP);c.drawArc(oval,135f,225f,false,p);p.shader=null;p.color=0xFFF04765.toInt();c.drawArc(oval,360f,45f,false,p)
        for(i in 0..60){val angle=Math.toRadians(135.0+270.0*i/60);val major=i%5==0;val (x,y)=point(83f,angle);val (xx,yy)=point(if(major)73f else 78f,angle)
            p.style=Paint.Style.STROKE;p.color=if(i>=50)0xFFF15D79.toInt() else if(major)fg else soft;p.strokeWidth=if(major)2f else .85f;c.drawLine(x,y,xx,yy,p)
            if(major){val (tx,ty)=point(63f,angle);text(c,(i/5).toString(),tx,ty+4f,13f,fg,true)}}
        circle(c,50f,RadialGradient(100f,100f,50f,if(dark)intArrayOf(0xFF07101F.toInt(),0xFF0B1C34.toInt(),0xFF10294C.toInt()) else intArrayOf(Color.WHITE,0xFFF4F7FF.toInt(),0xFFE5EBF8.toInt()),null,Shader.TileMode.CLAMP))
        text(c,"RPM",100f,67f,14f,fg,true);text(c,"×1000 r/min",100f,78f,8.5f,soft)
        oval.set(52f,149f,148f,170f);p.style=Paint.Style.FILL;p.shader=LinearGradient(0f,149f,0f,170f,if(dark)intArrayOf(0xFF284B7A.toInt(),0xFF0B1B31.toInt()) else intArrayOf(0xFFE2E9FA.toInt(),0xFFCCD8F2.toInt()),null,Shader.TileMode.CLAMP);c.drawRoundRect(oval,10f,10f,p);p.shader=null;p.style=Paint.Style.STROKE;p.strokeWidth=1f;p.color=if(dark)0xFF50A6E9.toInt() else 0xFFB7C7E8.toInt();c.drawRoundRect(oval,10f,10f,p);p.style=Paint.Style.FILL
        return b
    }
    override fun onDraw(c:Canvas){
        super.onDraw(c);val side=min(width,height).toFloat();if(side<=0f)return
        val pixels=side.toInt().coerceIn(1,1024);val bitmap=face?.takeIf{it.width==pixels}?:buildFace(pixels).also{face=it}
        c.save();c.translate((width-side)/2,(height-side)/2);c.scale(side/200f,side/200f)
        p.shader=null;p.style=Paint.Style.FILL;p.color=Color.WHITE;c.drawBitmap(bitmap,null,RectF(0f,0f,200f,200f),p)
        if(target!=null){val angle=Math.toRadians(135.0+270.0*shown/12000.0);val (x,y)=point(77f,angle)
            val nx=(-sin(angle)*2.8).toFloat();val ny=(cos(angle)*2.8).toFloat();val back=point(-10f,angle)
            needle.reset();needle.moveTo(x,y);needle.lineTo(100f+nx,100f+ny);needle.lineTo(back.first,back.second);needle.lineTo(100f-nx,100f-ny);needle.close()
            p.style=Paint.Style.FILL;p.color=0xFFF73858.toInt();if(dark)p.setShadowLayer(4f,0f,0f,p.color);p.shader=LinearGradient(100f-nx,100f-ny,100f+nx,100f+ny,intArrayOf(0xFFFFE1E7.toInt(),0xFFFF536E.toInt(),0xFFB51035.toInt()),null,Shader.TileMode.CLAMP);c.drawPath(needle,p);p.clearShadowLayer();p.shader=null
        }
        circle(c,8.3f,LinearGradient(94f,94f,106f,106f,0xFFE0EFFF.toInt(),0xFF315C9C.toInt(),Shader.TileMode.CLAMP))
        circle(c,6.5f,RadialGradient(97f,96f,10f,intArrayOf(0xFF728EAF.toInt(),0xFF223E64.toInt(),0xFF061222.toInt()),null,Shader.TileMode.CLAMP))
        text(c,target?.let{String.format(Locale.US,"%.1f",it/1000.0)}?:"—",100f,137f,31f,fg,true)
        text(c,"TP "+(throttle?.let{String.format(Locale.US,"%.1f°",it)}?:"—"),100f,163.5f,13f,cyan,true)
        c.restore()
    }
}

/** Small vector-style icons, drawn locally with no new Android dependencies. */
private class IconDrawable(private val key:String,private val ink:Int): Drawable(){
    private val p=Paint(Paint.ANTI_ALIAS_FLAG);private val path=Path()
    override fun draw(c:Canvas){
        if(bounds.isEmpty)return;c.save();c.translate(bounds.left.toFloat(),bounds.top.toFloat());c.scale(bounds.width()/24f,bounds.height()/24f)
        p.color=ink;p.strokeWidth=1.7f;p.style=Paint.Style.STROKE;p.strokeCap=Paint.Cap.ROUND;p.strokeJoin=Paint.Join.ROUND
        fun line(x:Float,y:Float,xx:Float,yy:Float)=c.drawLine(x,y,xx,yy,p)
        fun poly(vararg xy:Float){path.reset();path.moveTo(xy[0],xy[1]);for(i in 2 until xy.size step 2)path.lineTo(xy[i],xy[i+1]);c.drawPath(path,p)}
        when(key){
            "battery_v"->{c.drawRoundRect(2f,7f,22f,20f,2f,2f,p);line(6f,4f,9f,4f);line(15f,4f,18f,4f);line(6f,13f,10f,13f);line(8f,11f,8f,15f);line(15f,13f,19f,13f)}
            "ect_c","ect_v","iat_c","iat_v"->{poly(9f,15f,9f,4f,11f,2f,13f,2f,15f,4f,15f,15f);c.drawCircle(12f,17f,4f,p);line(12f,7f,12f,17f);line(18f,6f,21f,6f);line(18f,10f,20f,10f)}
            "mode"->{poly(2f,7f,12f,2f,22f,7f,12f,12f,2f,7f);poly(2f,12f,12f,17f,22f,12f);poly(2f,17f,12f,22f,22f,17f)}
            "o2"->{p.style=Paint.Style.FILL;p.typeface=Typeface.DEFAULT_BOLD;p.textSize=16f;c.drawText("O",2f,17f,p);p.textSize=9f;c.drawText("2",15f,21f,p)}
            "fan"->{c.drawCircle(12f,12f,2f,p);for(i in 0..3){c.save();c.rotate(i*90f,12f,12f);c.drawOval(10f,2f,17f,10f,p);c.restore()}}
            "starter"->{c.drawArc(3f,3f,21f,21f,-55f,290f,false,p);line(12f,2f,12f,12f)}
            "ssw"->{poly(6f,3f,17f,3f,11f,19f,16f,19f,16f,22f,3f,22f,3f,19f,7f,19f,13f,5f)}
            "bas"->{poly(2f,20f,12f,4f,21f,20f,2f,20f);line(12f,10f,12f,15f);line(12f,17f,12f,18f)}
            "pump","fuel_trim_ratio"->{c.drawRoundRect(3f,3f,15f,21f,2f,2f,p);c.drawRect(6f,6f,12f,11f,p);poly(15f,15f,18f,15f,18f,19f,21f,19f,21f,9f,18f,6f);line(1f,22f,17f,22f)}
            "afr_est"->{poly(12f,2f,15f,9f,19f,6f,22f,15f,20f,20f,12f,23f,5f,20f,2f,15f,8f,8f,8f,14f,12f,2f)}
            "wave"->{poly(1f,12f,5f,12f,8f,6f,12f,19f,15f,10f,18f,12f,23f,12f)}
            "stop"->{p.style=Paint.Style.FILL;c.drawRoundRect(5f,5f,19f,19f,2f,2f,p)}
            "settings"->{c.drawCircle(12f,12f,7f,p);c.drawCircle(12f,12f,3f,p);for(i in 0..7){c.save();c.rotate(i*45f,12f,12f);c.drawRect(10f,1f,14f,5f,p);c.restore()}}
            "tps_v"->{c.drawCircle(12f,12f,8f,p);line(4f,20f,20f,4f);c.drawCircle(12f,12f,2f,p)}
            "injection_ms"->{poly(5f,17f,15f,7f,19f,11f,9f,21f,5f,17f);poly(13f,5f,17f,1f,23f,7f,19f,11f);line(3f,22f,5f,20f)}
            "play"->{p.style=Paint.Style.FILL;poly(6f,3f,21f,12f,6f,21f,6f,3f)}
            "engine"->{poly(2f,8f,6f,8f,6f,5f,14f,5f,17f,8f,21f,8f,21f,18f,16f,18f,14f,21f,7f,21f,7f,17f,2f,17f,2f,8f);line(0f,9f,0f,16f);line(9f,2f,14f,2f)}
            "print"->{c.drawRoundRect(2f,7f,22f,17f,2f,2f,p);c.drawRect(6f,2f,18f,7f,p);c.drawRect(6f,13f,18f,22f,p);line(17f,10f,19f,10f)}
            "speed_raw","ignition_deg","tp1_deg","tp2_deg","ap1_deg","ap2_deg"->{c.drawArc(3f,3f,21f,21f,140f,260f,false,p);line(12f,12f,18f,7f);c.drawCircle(12f,12f,1.5f,p)}
            else->{poly(13f,2f,4f,14f,11f,14f,9f,22f,20f,10f,13f,10f,13f,2f)}
        }
        c.restore()
    }
    override fun setAlpha(alpha:Int){p.alpha=alpha;invalidateSelf()}
    override fun setColorFilter(filter:ColorFilter?){p.colorFilter=filter}
    @Suppress("DEPRECATION") override fun getOpacity()=PixelFormat.TRANSLUCENT
}
