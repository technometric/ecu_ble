package com.ecupro.diag

import android.animation.ValueAnimator
import android.app.Activity
import android.app.AlertDialog
import android.content.res.ColorStateList
import android.graphics.*
import android.graphics.drawable.Drawable
import android.graphics.drawable.GradientDrawable
import android.graphics.drawable.LayerDrawable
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
    // Native glass-style highlights, without expensive live backdrop blur.
    private fun cardBg(): Drawable {
        val base = GradientDrawable(GradientDrawable.Orientation.TOP_BOTTOM, if(dark)
            intArrayOf(c("#294F7B"), c("#142B4A"), c("#0B192E")) else
            intArrayOf(c("#FFFFFF"), c("#F8F9FF"), c("#E8EDF9"))).apply {
            cornerRadius=dp(10).toFloat(); setStroke(dp(1),edge)
        }
        val sheen=GradientDrawable(GradientDrawable.Orientation.TOP_BOTTOM, intArrayOf(
            c(if(dark) "#32C9E8FF" else "#BBFFFFFF"), Color.TRANSPARENT, Color.TRANSPARENT)).apply {
            cornerRadius=dp(9).toFloat()
        }
        return LayerDrawable(arrayOf<Drawable>(base,sheen)).apply { setLayerInset(1,dp(1),dp(1),dp(1),dp(1)) }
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
        val reserve=max(dp(128),panel.height-dp(78)-rows*dp(50))
        val target=min(reserve,min(dp(190), min(panel.width/2, max(dp(128),(panel.height*0.34f).toInt()))))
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
        val height=if(scroll.height>0)(scroll.height/rows-dp(4)).coerceIn(dp(46),dp(72)) else dp(48)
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
        a.findViewById<View>(R.id.root).background=fill(0,c(if(dark)"#081321" else "#EEF0FA"),c(if(dark)"#102745" else "#DFE6F7"))
        a.findViewById<View>(R.id.header).background=fill(12,c("#243F78"),c("#101D45"),c("#648AC5"))
        a.findViewById<TextView>(R.id.parameter_heading).setTextColor(if(dark) c("#D5E9FF") else c("#34336D"))
        a.findViewById<TextView>(R.id.search_title).setTextColor(ink)
        a.findViewById<TextView>(R.id.search_hint).setTextColor(muted)
        a.findViewById<ImageButton>(R.id.usage_settings).background=fill(10,c("#314D7A"),c("#132641"),c("#648AC5"))
        a.findViewById<ImageButton>(R.id.check_update).background=fill(10,c("#314D7A"),c("#132641"),c("#648AC5"))
        for((id,key) in listOf(R.id.live to "play",R.id.dtc to "engine",R.id.print_receipt to "print")) {
            val button=a.findViewById<Button>(id);val primary=id==R.id.live
            val fg=if(primary)Color.WHITE else ink
            val normal=if(primary)fill(12,c(if(dark)"#087BDF" else "#7662EE"),c(if(dark)"#5933D8" else "#4832AF"),if(dark)c("#67DDFF") else null) else cardBg()
            button.background=StateListDrawable().apply {
                addState(intArrayOf(-android.R.attr.state_enabled),fill(12,track))
                addState(intArrayOf(),RippleDrawable(ColorStateList.valueOf(0x33FFFFFF),normal,null))
            }
            button.setTextColor(ColorStateList(arrayOf(intArrayOf(-android.R.attr.state_enabled),intArrayOf()),intArrayOf(muted,fg)))
            button.textSize=11f;button.minWidth=0;button.minimumWidth=0;button.setPadding(dp(5),0,dp(5),0)
            button.compoundDrawablePadding=dp(3)
            button.setCompoundDrawables(IconDrawable(key,fg).apply{setBounds(0,0,dp(17),dp(17))},null,null,null)
        }
        if(::gauge.isInitialized)gauge.setDark(dark)
        cards.values.forEach { it.style() }
    }
    private fun iconColor(key: String) = when(key){"battery_v"->c(if(dark)"#42FF9B" else "#008545");"ect_c","ect_v","iat_c","iat_v"->c(if(dark)"#FF83A9" else "#C33C55");else->accent}
    private inner class MetricCard(val key: String, private val label: String, major: Boolean) {
        val root=LinearLayout(a).apply{orientation=LinearLayout.HORIZONTAL;gravity=Gravity.CENTER_VERTICAL;setPadding(dp(5),dp(3),dp(5),dp(3));clipToPadding=false}
        private val icon=ImageView(a)
        private val column=LinearLayout(a).apply{orientation=LinearLayout.VERTICAL;gravity=Gravity.CENTER_VERTICAL}
        private val title=text(if(major)10f else 10f).apply{text=short[key]?:label}
        val value=text(if(major)19f else 15f,true).apply{text="—"}
        private val bar=if(range(key)!=null) ProgressBar(a,null,android.R.attr.progressBarStyleHorizontal).apply {max=1000;progress=0;isIndeterminate=false;importantForAccessibility=View.IMPORTANT_FOR_ACCESSIBILITY_NO} else null
        private val indicator=if(key in flagKeys) SwitchIndicator(a) else null
        init {
            root.addView(icon,LinearLayout.LayoutParams(dp(22),dp(22)).apply{marginEnd=dp(5)})
            root.addView(column,LinearLayout.LayoutParams(0,ViewGroup.LayoutParams.MATCH_PARENT,1f))
            column.addView(title,LinearLayout.LayoutParams(-1,-2));column.addView(value,LinearLayout.LayoutParams(-1,-2))
            bar?.let { column.addView(it,LinearLayout.LayoutParams(-1,dp(5)).apply{topMargin=dp(2)}) }
            indicator?.let { root.addView(it,LinearLayout.LayoutParams(dp(30),dp(18)).apply{marginStart=dp(3)}) }
            root.isClickable=false;root.isFocusable=false;icon.importantForAccessibility=View.IMPORTANT_FOR_ACCESSIBILITY_NO
            observe(value) { update(it) };style()
        }
        fun style() {
            root.background=cardBg();title.setTextColor(muted);value.setTextColor(ink)
            icon.setImageDrawable(IconDrawable(key,iconColor(key)))
            bar?.progressTintList=ColorStateList.valueOf(iconColor(key));bar?.progressBackgroundTintList=ColorStateList.valueOf(track)
            indicator?.setPalette(track,c(if(dark)"#19D778" else "#0BAF65"))
            update(value.text.toString())
        }
        private fun update(s: String) {
            val r=range(key); val n=number(s)
            if(r!=null&&bar!=null){
                val progress=if(n==null)0 else (((n-r.first)/(r.second-r.first)).coerceIn(0.0,1.0)*1000).roundToInt()
                if(bar.progress!=progress){ if(Build.VERSION.SDK_INT>=24 && root.isShown)bar.setProgress(progress,true) else bar.progress=progress }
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

/** Passive Cupertino-style indicator: not clickable, no ECU command attached. */
private class SwitchIndicator(context: android.content.Context): View(context){
    private val p=Paint(Paint.ANTI_ALIAS_FLAG);private val rect=RectF();private var state:Boolean?=null
    private var off=0;private var on=0
    init{isClickable=false;isFocusable=false;importantForAccessibility=IMPORTANT_FOR_ACCESSIBILITY_NO}
    fun setPalette(o:Int,n:Int){off=o;on=n;invalidate()}
    fun setState(v:Boolean?){if(state!=v){state=v;invalidate()}}
    override fun onDraw(canvas:Canvas){
        val h=height.toFloat();val w=width.toFloat();rect.set(0f,0f,w,h);p.color=if(state==true)on else off;p.alpha=if(state==null)100 else 255
        canvas.drawRoundRect(rect,h/2,h/2,p);if(state!=null){p.color=Color.WHITE;p.alpha=255;canvas.drawCircle(if(state==true)w-h/2 else h/2,h/2,h*0.38f,p)}
    }
}

/** Native resolution-independent dial. Digital text uses the actual RPM, needle
 * is clamped to the visual scale only. Missing input stays unknown, not zero. */
private class RpmDial(context: android.content.Context): View(context){
    private val p=Paint(Paint.ANTI_ALIAS_FLAG);private val oval=RectF();private var dark=true
    private var shown=0f;private var target:Double?=null;private var throttle:Double?=null;private var anim:ValueAnimator?=null
    private var rim:Shader?=null
    private var dialFace:Shader?=null
    init { setLayerType(LAYER_TYPE_SOFTWARE,null);importantForAccessibility=IMPORTANT_FOR_ACCESSIBILITY_YES;describe() }
    fun setDark(value:Boolean){dark=value;rim=SweepGradient(100f,100f,if(dark)intArrayOf(0xFF58CBFF.toInt(),0xFF855BFF.toInt(),0xFFEC365C.toInt(),0xFF243D65.toInt(),0xFF58CBFF.toInt()) else intArrayOf(0xFF9EAEEB.toInt(),0xFFBCC9FA.toInt(),0xFFE65C78.toInt(),0xFFE3E8F9.toInt(),0xFF9EAEEB.toInt()),null);dialFace=RadialGradient(100f,100f,96f,if(dark)intArrayOf(0xFF071327.toInt(),0xFF142D55.toInt(),0xFF0B1930.toInt()) else intArrayOf(0xFFFFFFFF.toInt(),0xFFF6F8FF.toInt(),0xFFE0E6F7.toInt()),null,Shader.TileMode.CLAMP);invalidate()}
    fun setThrottle(v:Double?){throttle=v;describe();invalidate()}
    fun setRpm(v:Double?){
        if(target==v)return;target=v;anim?.cancel();describe()
        val end=(v?:0.0).coerceIn(0.0,12000.0).toFloat()
        if(v==null || !isShown || (Build.VERSION.SDK_INT>=26&&!ValueAnimator.areAnimatorsEnabled())){shown=end;invalidate();return}
        anim=ValueAnimator.ofFloat(shown,end).apply{duration=160;interpolator=DecelerateInterpolator();addUpdateListener{shown=it.animatedValue as Float;invalidate()};start()}
    }
    fun dispose(){anim?.cancel();anim=null}
    override fun onDetachedFromWindow(){dispose();super.onDetachedFromWindow()}
    private fun describe(){contentDescription="RPM ${target?.let{String.format(Locale.US,"%.0f",it)}?:"unavailable"}, throttle ${throttle?.let{String.format(Locale.US,"%.1f degrees",it)}?:"unavailable"}"}
    private fun point(radius:Float,angle:Double)=Pair(100f+radius*cos(angle).toFloat(),100f+radius*sin(angle).toFloat())
    private fun text(canvas:Canvas,s:String,x:Float,y:Float,size:Float,color:Int,bold:Boolean=false){p.shader=null;p.style=Paint.Style.FILL;p.color=color;p.textAlign=Paint.Align.CENTER;p.textSize=size;p.typeface=if(bold)Typeface.DEFAULT_BOLD else Typeface.DEFAULT;canvas.drawText(s,x,y,p)}
    override fun onDraw(canvas:Canvas){
        super.onDraw(canvas);val side=min(width,height).toFloat();if(side<=0f)return
        canvas.save();canvas.translate((width-side)/2,(height-side)/2);canvas.scale(side/200f,side/200f)
        val fg=if(dark)0xFFF5F8FF.toInt() else 0xFF202751.toInt();val soft=if(dark)0xFFA8C6EC.toInt() else 0xFF56638D.toInt();val cyan=if(dark)0xFF41DFFF.toInt() else 0xFF6940D9.toInt()
        p.style=Paint.Style.FILL;p.shader=dialFace;canvas.drawCircle(100f,100f,95f,p)
        p.style=Paint.Style.STROKE;p.strokeWidth=5f;p.shader=rim;canvas.drawCircle(100f,100f,92f,p);p.shader=null
        oval.set(15f,15f,185f,185f);p.strokeWidth=3f;p.color=0xFFDC4567.toInt();canvas.drawArc(oval,135f+270f*10/12,45f,false,p)
        for(i in 0..60){val angle=Math.toRadians(135.0+270.0*i/60);val major=i%5==0;val (x,y)=point(84f,angle);val (xx,yy)=point(if(major)75f else 79f,angle);p.color=if(i>=50)0xFFDF5573.toInt() else if(major)fg else soft;p.strokeWidth=if(major)1.8f else 0.8f;canvas.drawLine(x,y,xx,yy,p);if(major){val (tx,ty)=point(65f,angle);text(canvas,(i/5).toString(),tx,ty+3.5f,11f,fg,true)}}
        text(canvas,"RPM ×1000",100f,66f,11f,soft,true)
        if(target!=null){val angle=Math.toRadians(135.0+270.0*shown/12000.0);val (x,y)=point(78f,angle);p.style=Paint.Style.STROKE;p.strokeWidth=3f;p.strokeCap=Paint.Cap.ROUND;p.color=if(dark)0xFFFF526E.toInt() else 0xFFCC3157.toInt();if(dark)p.setShadowLayer(4f,0f,0f,p.color);canvas.drawLine(100f,100f,x,y,p);p.clearShadowLayer();p.strokeCap=Paint.Cap.BUTT}
        p.style=Paint.Style.FILL;p.color=cyan;canvas.drawCircle(100f,100f,5f,p)
        text(canvas,target?.let{String.format(Locale.US,"%.1f",it/1000.0)}?:"—",100f,127f,30f,fg,true)
        oval.set(54f,139f,146f,160f);p.color=if(dark)0xFF203E67.toInt() else 0xFFE1E5FA.toInt();canvas.drawRoundRect(oval,10f,10f,p)
        text(canvas,"TP "+(throttle?.let{String.format(Locale.US,"%.1f°",it)}?:"—"),100f,153.5f,12f,cyan,true)
        canvas.restore()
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
