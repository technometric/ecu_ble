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
    private lateinit var mode: TextView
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
    private val ink get() = c(if (dark) "#FFFFFF" else "#171D4B")
    private val muted get() = c(if (dark) "#D0E2F8" else "#4D5675")
    private val accent get() = c(if (dark) "#08D9FF" else "#6940D9")
    private val track get() = c(if (dark) "#263B58" else "#D6DAEA")
    private val edge get() = c(if (dark) "#80B5E8" else "#D8DCEF")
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
        button.textSize=12f; button.setTypeface(Typeface.DEFAULT,Typeface.BOLD)
        button.minWidth=0;button.minimumWidth=0;button.minHeight=0;button.minimumHeight=0
        button.includeFontPadding=false;button.isSingleLine=true
        button.gravity=Gravity.START or Gravity.CENTER_VERTICAL
        button.letterSpacing=0.015f
        button.stateListAnimator=null
        val iconKey=if(key=="play" && button.text.toString().startsWith("Stop",true)) "stop" else key
        val icon=IconDrawable(iconKey,fg).apply{setBounds(0,0,dp(17),dp(17))}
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
        val available=button.width-dp(8)-iconWidth-button.compoundDrawablePadding-2
        val desired=android.util.TypedValue.applyDimension(android.util.TypedValue.COMPLEX_UNIT_SP,12f,a.resources.displayMetrics)
        val minimum=android.util.TypedValue.applyDimension(android.util.TypedValue.COMPLEX_UNIT_SP,10f,a.resources.displayMetrics)
        val measured=button.paint.measureText(label.toString())
        if(available>0 && measured>0f){
            val next=(button.textSize*available/measured).coerceIn(minimum,desired)
            if(abs(next-button.textSize)>.5f)button.setTextSize(android.util.TypedValue.COMPLEX_UNIT_PX,next)
        }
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
        top.addView(gauge, LinearLayout.LayoutParams(0,ViewGroup.LayoutParams.MATCH_PARENT,1.08f).apply { marginEnd=dp(3) })
        val side = LinearLayout(a).apply { orientation=LinearLayout.VERTICAL }
        top.addView(side,LinearLayout.LayoutParams(0,ViewGroup.LayoutParams.MATCH_PARENT,.92f).apply { marginStart=dp(3) })
        for((key,label) in listOf("battery_v" to "Battery Voltage", "ect_c" to "Engine Temperature")) {
            val card=MetricCard(key,label,true);cards[key]=card
            side.addView(card.root,LinearLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT,0,1f).apply { topMargin=dp(2);bottomMargin=dp(2) })
        }
        rpm = text(16f).apply { text="—" }; tp = text(16f).apply { text="—" }
        mode = text(16f).apply { text="—" }
        observe(rpm) { gauge.setRpm(number(it)) }; observe(tp) { gauge.setThrottle(number(it)) }
        observe(mode) { gauge.setMode(it) }
        fitTop()
    }
    @Suppress("UNUSED_PARAMETER")
    fun cell(key: String, label: String, major: Boolean): TextView {
        if(key=="rpm") return rpm
        if(key=="tps_deg") return tp
        if(key=="mode") return mode
        cards[key]?.let { return it.value }
        val card=MetricCard(key,label,false); cards[key]=card;lower.add(card)
        grid.addView(card.root, rowParams(CellSlot(lower.lastIndex/2,lower.lastIndex%2,1),dp(48)))
        fitTop();fitRows();return card.value
    }
    private fun fitTop() {
        if(panel.height<=0 || panel.width<=0)return
        // Reserve vertical space for parameter rows, actions and section title.
        val rows=(lower.size+1)/2
        val reserve=max(dp(136),panel.height-dp(68)-rows*dp(46))
        // The dial includes a separate badge below its circular face (200:224).
        val ideal=min(dp(228),(panel.width*.54f*1.12f).roundToInt())
        val target=min(reserve,max(dp(136),ideal))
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
        val height=if(scroll.height>0)(scroll.height/rows-dp(4)).coerceIn(dp(42),dp(76)) else dp(48)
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
        // Keep system bars visually attached to the navy header, with existing icon policy.
        a.window.statusBarColor=c(if(dark) "#050B18" else "#20254E")
        a.window.navigationBarColor=c(if(dark) "#020611" else "#20254E")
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
        val root=LinearLayout(a).apply{orientation=LinearLayout.HORIZONTAL;gravity=Gravity.CENTER_VERTICAL;setPadding(dp(5),dp(2),dp(5),dp(2));clipToPadding=false}
        private val icon=ImageView(a)
        private val column=LinearLayout(a).apply{orientation=LinearLayout.VERTICAL;gravity=Gravity.CENTER_VERTICAL}
        private val title=text(10f).apply{text=if(key=="bas") "Bank Angle" else short[key]?:label}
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
            indicator?.let { root.addView(it,LinearLayout.LayoutParams(dp(38),dp(22)).apply{marginStart=dp(3)}) }
            root.isClickable=false;root.isFocusable=false;icon.importantForAccessibility=View.IMPORTANT_FOR_ACCESSIBILITY_NO
            observe(value) { update(it) };style()
        }
        fun style() {
            root.background=cardBg(if(major)iconColor(key) else accent);title.setTextColor(muted);value.setTextColor(ink)
            icon.background=GlassSurface(dp(7).toFloat(),dark,iconColor(key),false,false)
            icon.setImageDrawable(IconDrawable(key,iconColor(key)))
            bar?.setPalette(track,if(major)iconColor(key) else accent,dark)
            indicator?.setPalette(c(if(dark)"#354C6D" else "#A8B3C8"),c(if(dark)"#08DB44" else "#0BAF65"))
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
            indicator?.setState(when(s.trim().uppercase(Locale.US)){"ON"->true;"OFF"->false;else->null})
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

/** Deep optical glass with a dark core and concentrated rim reflections. */
private class GlassSurface(private val radius:Float,private val dark:Boolean,private val accent:Int,
                           private val primary:Boolean=false,private val header:Boolean=false):Drawable(){
    private val p=Paint(Paint.ANTI_ALIAS_FLAG);private val r=RectF();private val inner=RectF();private val shape=Path();private val shine=Path()
    private var base:Shader?=null;private var glow:Shader?=null;private var reflection:Shader?=null;private var border:Shader?=null
    private var topGlint:Shader?=null;private var bottomGlint:Shader?=null
    private var opacity=255
    override fun onBoundsChange(b:Rect){
        super.onBoundsChange(b);r.set(b.left+1.2f,b.top+1.2f,b.right-1.2f,b.bottom-1.2f)
        if(r.width()<=0||r.height()<=0)return
        val w=r.width();val h=r.height();val l=r.left;val t=r.top
        shape.reset();shape.addRoundRect(r,radius,radius,Path.Direction.CW)
        inner.set(r);inner.inset(max(1.5f,radius*.14f),max(1.5f,radius*.14f))
        val colors=when{
            primary && dark -> intArrayOf(0xFF467EFF.toInt(),0xFF102ECC.toInt(),0xFF130D78.toInt(),0xFF710CC2.toInt())
            primary -> intArrayOf(0xFF927DF6.toInt(),0xFF5940DB.toInt(),0xFF34249E.toInt(),0xFF6747C5.toInt())
            dark -> intArrayOf(0xFF24436A.toInt(),0xFF0C203B.toInt(),0xFF040C1B.toInt(),0xFF102644.toInt())
            else -> intArrayOf(Color.WHITE,0xFFF9FBFF.toInt(),0xFFEDF1FA.toInt(),0xFFDFE7F8.toInt())
        }
        base=LinearGradient(l,t,l+w*.23f,t+h,colors,floatArrayOf(0f,.22f,.63f,1f),Shader.TileMode.CLAMP)
        glow=RadialGradient(l+w*.86f,t+h*1.18f,w*.48f,intArrayOf((accent and 0x00FFFFFF) or (if(dark)0x36000000 else 0x10000000),Color.TRANSPARENT),null,Shader.TileMode.CLAMP)
        reflection=LinearGradient(l,t,l,t+h*.55f,intArrayOf(if(dark)0x38FFFFFF else 0xEFFFFFFF.toInt(),if(dark)0x0CFFFFFF else 0x50FFFFFF,Color.TRANSPARENT),floatArrayOf(0f,.25f,1f),Shader.TileMode.CLAMP)
        border=LinearGradient(l,t,r.right,r.bottom,
            if(dark)intArrayOf(0xFFD6EFFF.toInt(),0xFF699AD5.toInt(),0xFF33547D.toInt(),0xFF739DD2.toInt(),accent)
            else intArrayOf(Color.WHITE,0xFFE3EAF8.toInt(),0xFFB9C5E2.toInt(),0xFFE6ECFA.toInt(),Color.WHITE),
            floatArrayOf(0f,.18f,.50f,.82f,1f),Shader.TileMode.CLAMP)
        topGlint=RadialGradient(l+w*.22f,t+h*.015f,max(2f,w*.30f),intArrayOf(if(dark)0xCCB8F4FF.toInt() else Color.WHITE,if(dark)0x405EAFFF else 0x50FFFFFF,Color.TRANSPARENT),floatArrayOf(0f,.18f,1f),Shader.TileMode.CLAMP)
        bottomGlint=RadialGradient(l+w*.69f,r.bottom,max(2f,w*.32f),intArrayOf(if(dark)(accent and 0xFFFFFF) or 0xCC000000.toInt() else 0x80FFFFFF.toInt(),Color.TRANSPARENT),null,Shader.TileMode.CLAMP)
        shine.reset();shine.moveTo(l,t);shine.lineTo(r.right,t);shine.lineTo(r.right,t+h*.19f);shine.cubicTo(l+w*.77f,t+h*.12f,l+w*.23f,t+h*.52f,l,t+h*.35f);shine.close()
    }
    private fun layer(canvas:Canvas,shader:Shader?,path:Path){p.color=Color.WHITE;p.alpha=opacity;p.style=Paint.Style.FILL;p.shader=shader;canvas.drawPath(path,p);p.shader=null}
    override fun draw(canvas:Canvas){
        if(r.width()<=0||r.height()<=0)return
        layer(canvas,base,shape);layer(canvas,glow,shape)
        canvas.save();canvas.clipPath(shape);layer(canvas,reflection,shine);canvas.restore()
        p.color=Color.WHITE;p.alpha=opacity;p.style=Paint.Style.STROKE;p.strokeWidth=max(1.1f,radius*.115f);p.shader=border;canvas.drawPath(shape,p)
        if(dark){
            // Only the rim lights up; keep the main reading area deep navy.
            p.color=Color.WHITE;p.alpha=opacity;p.strokeWidth=max(1.8f,radius*.19f);p.shader=topGlint;canvas.drawPath(shape,p)
            p.color=Color.WHITE;p.alpha=opacity;p.shader=bottomGlint;canvas.drawPath(shape,p)
        }
        p.shader=null;p.color=if(dark)0x24E0F1FF else 0xB0FFFFFF.toInt();p.alpha=(Color.alpha(p.color)*opacity/255);p.strokeWidth=.8f
        if(inner.width()>0&&inner.height()>0)canvas.drawRoundRect(inner,max(1f,radius-2f),max(1f,radius-2f),p)
        if(header){p.style=Paint.Style.STROKE;p.color=Color.WHITE;p.alpha=opacity;p.shader=topGlint;p.strokeWidth=1.5f;canvas.drawLine(r.left+radius,r.bottom-1f,r.right-radius,r.bottom-1f,p)}
        p.shader=null;p.style=Paint.Style.FILL;p.alpha=255
    }
    override fun setAlpha(alpha:Int){opacity=alpha;invalidateSelf()}
    override fun setColorFilter(filter:ColorFilter?){p.colorFilter=filter;invalidateSelf()}
    @Suppress("DEPRECATION") override fun getOpacity()=PixelFormat.TRANSLUCENT
}

/** Resolution-independent navy backdrop and luminous automotive light ribbons. */
private class DashboardBackdrop(private val dark:Boolean):Drawable(){
    private val p=Paint(Paint.ANTI_ALIAS_FLAG);private val curves=ArrayList<Path>();private var base:Shader?=null;private var glow:Shader?=null;private var glow2:Shader?=null;private var line:Shader?=null;private var h=0f
    override fun onBoundsChange(b:Rect){
        super.onBoundsChange(b);if(b.width()<=0||b.height()<=0)return
        val l=b.left.toFloat();val t=b.top.toFloat();val w=b.width().toFloat();h=b.height().toFloat()
        base=LinearGradient(l,t,l+w,t+h,if(dark)intArrayOf(0xFF020611.toInt(),0xFF071329.toInt(),0xFF02050E.toInt()) else intArrayOf(0xFFF7F8FF.toInt(),0xFFE6EBFA.toInt(),0xFFF5F7FF.toInt()),null,Shader.TileMode.CLAMP)
        glow=RadialGradient(l+w*.06f,t+h*.25f,w*.75f,if(dark)intArrayOf(0x70204EA8,0x18245CBC,Color.TRANSPARENT) else intArrayOf(0x30A7B5EA,Color.TRANSPARENT),null,Shader.TileMode.CLAMP)
        glow2=RadialGradient(l+w*.78f,t+h*.98f,w*.67f,if(dark)intArrayOf(0x902143B4.toInt(),0x202858BC,Color.TRANSPARENT) else intArrayOf(0x30A7B5EA,Color.TRANSPARENT),null,Shader.TileMode.CLAMP)
        curves.clear()
        curves.add(Path().apply{moveTo(l-w*.12f,t+h*.10f);cubicTo(l+w*.32f,t+h*.18f,l+w*.57f,t+h*.025f,l+w*1.12f,t+h*.065f)})
        curves.add(Path().apply{moveTo(l-w*.12f,t+h*.99f);cubicTo(l+w*.32f,t+h*.90f,l+w*.64f,t+h*1.035f,l+w*1.12f,t+h*.92f)})
        curves.add(Path().apply{moveTo(l-w*.12f,t+h*.94f);cubicTo(l+w*.38f,t+h*1.02f,l+w*.72f,t+h*.89f,l+w*1.12f,t+h*.99f)})
        line=LinearGradient(l,t,l+w,t,if(dark)intArrayOf(0x001B83FF,0xFF147CFF.toInt(),0xFF8B45FF.toInt(),0xFF16DFFF.toInt(),0x0011AAFF) else intArrayOf(0x00858CF0,0x80858CF0.toInt(),0x0048C7FF),null,Shader.TileMode.CLAMP)
    }
    override fun draw(c:Canvas){
        p.color=Color.WHITE;p.style=Paint.Style.FILL;p.shader=base;c.drawRect(bounds,p)
        p.color=Color.WHITE;p.shader=glow;c.drawRect(bounds,p);p.color=Color.WHITE;p.shader=glow2;c.drawRect(bounds,p)
        p.style=Paint.Style.STROKE;p.strokeCap=Paint.Cap.ROUND;p.shader=line
        for(curve in curves){
            for((width,alpha) in listOf(16f to 10,8f to 22,3f to 80,1.2f to 220)){
                p.strokeWidth=max(1f,h/800f*width);p.alpha=if(dark)alpha else alpha/4;c.drawPath(curve,p)
            }
        }
        p.shader=null;p.alpha=255;p.style=Paint.Style.FILL
    }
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
        if(shown>0f){rect.right=.5f+(w-1f)*shown;p.style=Paint.Style.FILL;p.color=Color.WHITE;p.alpha=255;p.shader=LinearGradient(0f,0f,0f,h,intArrayOf(mixColor(tint,Color.WHITE,.52f),tint,mixColor(tint,Color.BLACK,.13f)),null,Shader.TileMode.CLAMP);c.drawRoundRect(rect,rad,rad,p);p.shader=null}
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
        val h=height.toFloat();val w=width.toFloat();if(h<2||w<h)return
        val col=if(state==true)on else off
        rect.set(1f,1f,w-1f,h-1f);p.style=Paint.Style.FILL;p.color=Color.WHITE;p.alpha=255
        p.shader=LinearGradient(0f,0f,0f,h,intArrayOf(mixColor(col,Color.WHITE,.30f),col,mixColor(col,Color.BLACK,.18f)),null,Shader.TileMode.CLAMP)
        canvas.drawRoundRect(rect,h/2,h/2,p);p.shader=null
        p.style=Paint.Style.STROKE;p.strokeWidth=max(1f,h*.045f);p.color=if(state==true)0xFFB3FFD0.toInt() else 0xFF97ACCA.toInt();canvas.drawRoundRect(rect,h/2,h/2,p);p.style=Paint.Style.FILL
        if(state!=null){
            val x=if(state==true)w-h/2 else h/2;val radius=h*.39f
            p.color=0x55000000;canvas.drawCircle(x,h/2+1f,radius,p)
            // Paint.color sets alpha. Reset it before the knob shader or the knob becomes translucent.
            p.color=Color.WHITE;p.alpha=255
            p.shader=LinearGradient(x,h*.10f,x,h*.9f,Color.WHITE,0xFFE1EAF8.toInt(),Shader.TileMode.CLAMP)
            canvas.drawCircle(x,h/2,radius,p);p.shader=null
            p.color=Color.WHITE;p.style=Paint.Style.STROKE;p.strokeWidth=.8f;canvas.drawCircle(x,h/2,radius-.5f,p);p.style=Paint.Style.FILL
        }else{
            p.color=0xFFD5E1F2.toInt();p.strokeWidth=max(1f,h*.09f);p.strokeCap=Paint.Cap.ROUND;canvas.drawLine(w*.42f,h*.5f,w*.58f,h*.5f,p)
        }
        p.alpha=255;p.shader=null
    }
}


/** Native resolution-independent dial. Digital text uses the actual RPM, needle
 * is clamped to the visual scale only. Missing input stays unknown, not zero. */
private class RpmDial(context: android.content.Context): View(context){
    private val p=Paint(Paint.ANTI_ALIAS_FLAG or Paint.FILTER_BITMAP_FLAG);private val oval=RectF();private var dark=true
    private var shown=0f;private var target:Double?=null;private var throttle:Double?=null;private var anim:ValueAnimator?=null
    private var face:Bitmap?=null;private val needle=Path()
    private var modeText="—"
    private val fg get()=if(dark)0xFFF5F8FF.toInt() else 0xFF17244C.toInt()
    private val soft get()=if(dark)0xFFBDD9F6.toInt() else 0xFF53658D.toInt()
    private val cyan get()=if(dark)0xFF62DFFF.toInt() else 0xFF6546C7.toInt()
    init{setLayerType(LAYER_TYPE_SOFTWARE,null);importantForAccessibility=IMPORTANT_FOR_ACCESSIBILITY_YES;describe()}
    fun setDark(value:Boolean){if(dark!=value||face==null){dark=value;face=null;invalidate()}}
    fun setThrottle(v:Double?){throttle=v;describe();invalidate()}
    fun setMode(v:String){modeText=v.trim().ifEmpty { "—" };describe();invalidate()}
    fun setRpm(v:Double?){
        if(target==v)return;target=v;anim?.cancel();describe()
        val end=(v?:0.0).coerceIn(0.0,12000.0).toFloat()
        if(v==null||!isShown||(Build.VERSION.SDK_INT>=26&&!ValueAnimator.areAnimatorsEnabled())){shown=end;invalidate();return}
        anim=ValueAnimator.ofFloat(shown,end).apply{duration=160;interpolator=DecelerateInterpolator();addUpdateListener{shown=it.animatedValue as Float;invalidate()};start()}
    }
    fun dispose(){anim?.cancel();anim=null;shown=(target?:0.0).coerceIn(0.0,12000.0).toFloat()}
    override fun onDetachedFromWindow(){dispose();face=null;super.onDetachedFromWindow()}
    override fun onSizeChanged(w:Int,h:Int,ow:Int,oh:Int){super.onSizeChanged(w,h,ow,oh);face=null}
    private fun describe(){contentDescription="RPM ${target?.let{String.format(Locale.US,"%.0f",it)}?:"unavailable"}, throttle ${throttle?.let{String.format(Locale.US,"%.1f degrees",it)}?:"unavailable"}, mode $modeText"}
    private fun point(r:Float,angle:Double)=Pair(100f+r*cos(angle).toFloat(),100f+r*sin(angle).toFloat())
    private fun text(c:Canvas,s:String,x:Float,y:Float,size:Float,color:Int,bold:Boolean=false){p.shader=null;p.style=Paint.Style.FILL;p.color=color;p.textAlign=Paint.Align.CENTER;p.textSize=size;p.typeface=if(bold)Typeface.create("sans-serif-condensed",Typeface.BOLD) else Typeface.DEFAULT;c.drawText(s,x,y,p)}
    private fun circle(c:Canvas,r:Float,shader:Shader){p.style=Paint.Style.FILL;p.color=Color.WHITE;p.alpha=255;p.shader=shader;c.drawCircle(100f,100f,r,p);p.shader=null}
    private fun ring(c:Canvas,r:Float,w:Float,shader:Shader){p.style=Paint.Style.STROKE;p.color=Color.WHITE;p.alpha=255;p.strokeWidth=w;p.shader=shader;c.drawCircle(100f,100f,r,p);p.shader=null}
    private fun buildFace(pixels:Int):Bitmap{
        val b=Bitmap.createBitmap(pixels,pixels,Bitmap.Config.ARGB_8888)
        val c=Canvas(b);c.scale(pixels/200f,pixels/200f)
        // Metal bezel: broad chrome rim, dark inner bevel and concentrated colored edge.
        if(dark) circle(c,99.5f,RadialGradient(100f,100f,100f,intArrayOf(Color.TRANSPARENT,0x003166FF,0x8042A6FF.toInt(),Color.TRANSPARENT),floatArrayOf(0f,.84f,.95f,1f),Shader.TileMode.CLAMP))
        val metal=if(dark) intArrayOf(0xFF15345D.toInt(),0xFF8DCBFF.toInt(),0xFFE8F8FF.toInt(),0xFF527EC4.toInt(),0xFF202C50.toInt(),0xFFB7C9F2.toInt(),0xFF263654.toInt()) else intArrayOf(0xFF899BBC.toInt(),Color.WHITE,0xFFC9D9F4.toInt(),0xFF7587AE.toInt(),Color.WHITE,0xFFACBCE0.toInt(),0xFF899BBC.toInt())
        circle(c,96f,LinearGradient(29f,10f,171f,190f,metal,floatArrayOf(0f,.15f,.24f,.43f,.65f,.82f,1f),Shader.TileMode.CLAMP))
        ring(c,95f,1f,LinearGradient(20f,20f,180f,180f,Color.WHITE,0xFF35547F.toInt(),Shader.TileMode.CLAMP))
        circle(c,90f,RadialGradient(100f,100f,90f,if(dark) intArrayOf(0xFF020610.toInt(),0xFF071226.toInt(),0xFF132C50.toInt(),0xFF020711.toInt()) else intArrayOf(Color.WHITE,0xFFF9FBFF.toInt(),0xFFE2E9F9.toInt(),0xFFBCC9E5.toInt()),floatArrayOf(0f,.63f,.92f,1f),Shader.TileMode.CLAMP))
        // Scale from 0 at 135 degrees to 12 at 405 degrees. The red region is visual only.
        val colors=if(dark) intArrayOf(0xFF1277FF.toInt(),0xFF31E6FF.toInt(),0xFF4275FF.toInt(),0xFFAA4AFF.toInt(),0xFFFF234D.toInt(),0xFFFF3456.toInt(),0xFF20234D.toInt(),0xFF1277FF.toInt()) else intArrayOf(0xFF638FE4.toInt(),0xFF75BDF3.toInt(),0xFF8A91E5.toInt(),0xFFAA73D8.toInt(),0xFFE54C74.toInt(),0xFFE54C74.toInt(),0xFFBCCBE9.toInt(),0xFF638FE4.toInt())
        val sweep=SweepGradient(100f,100f,colors,floatArrayOf(0f,.18f,.38f,.57f,.65f,.75f,.87f,1f))
        val matrix=Matrix();matrix.setRotate(135f,100f,100f);sweep.setLocalMatrix(matrix)
        ring(c,88f,4.2f,sweep)
        ring(c,90.7f,1.2f,LinearGradient(30f,12f,170f,188f,0xFFD5F3FF.toInt(),0xFF464B8E.toInt(),Shader.TileMode.CLAMP))
        oval.set(15f,15f,185f,185f);p.style=Paint.Style.STROKE;p.strokeCap=Paint.Cap.BUTT
        if(dark){p.color=0x8827A8FF.toInt();p.strokeWidth=5f;p.setShadowLayer(3.5f,0f,0f,p.color);c.drawArc(oval,135f,205f,false,p);p.clearShadowLayer()}
        p.color=Color.WHITE;p.alpha=255;p.strokeWidth=2.5f;p.shader=sweep;c.drawArc(oval,135f,270f,false,p);p.shader=null
        // Main ticks are brighter than the colored scale and remain readable in both themes.
        for(i in 0..60){
            val angle=Math.toRadians(135.0+270.0*i/60);val major=i%5==0
            val (x,y)=point(84f,angle);val (xx,yy)=point(if(major)73f else 79f,angle)
            p.style=Paint.Style.STROKE;p.color=if(major)fg else if(dark)0xFF8BB9E5.toInt() else soft;p.strokeWidth=if(major)1.85f else .8f;c.drawLine(x,y,xx,yy,p)
            if(major){val (tx,ty)=point(63.5f,angle);text(c,(i/5).toString(),tx,ty+4.3f,13.5f,fg,true)}
        }
        circle(c,48f,RadialGradient(100f,100f,48f,if(dark) intArrayOf(0xFF020610.toInt(),0xFF061127.toInt(),0xFF0A1D39.toInt()) else intArrayOf(Color.WHITE,0xFFF8FAFF.toInt(),0xFFE7EDF9.toInt()),null,Shader.TileMode.CLAMP))
        text(c,"RPM",100f,65f,15f,fg,true)
        oval.set(55f,155f,145f,177f);p.style=Paint.Style.FILL;p.color=Color.WHITE;p.alpha=255
        p.shader=LinearGradient(0f,155f,0f,177f,if(dark)intArrayOf(0xFF153C6C.toInt(),0xFF030B1B.toInt()) else intArrayOf(0xFFF8FAFF.toInt(),0xFFD9E4F8.toInt()),null,Shader.TileMode.CLAMP);c.drawRoundRect(oval,11f,11f,p)
        p.shader=null;p.style=Paint.Style.STROKE;p.strokeWidth=1.1f;p.color=if(dark)0xFF35A9FF.toInt() else 0xFF9EB5E3.toInt();c.drawRoundRect(oval,11f,11f,p);p.style=Paint.Style.FILL
        return b
    }
    private fun drawModeBadge(c:Canvas){
        // Chamfered instrument-cluster badge below the dial. It has no touch action.
        val shape=Path().apply{moveTo(39f,193f);lineTo(161f,193f);lineTo(173f,206f);lineTo(161f,220f);lineTo(39f,220f);lineTo(27f,206f);close()}
        p.color=Color.WHITE;p.alpha=255;p.style=Paint.Style.FILL
        p.shader=LinearGradient(0f,193f,0f,220f,if(dark)intArrayOf(0xFF284B7D.toInt(),0xFF07142A.toInt(),0xFF020812.toInt(),0xFF12345C.toInt()) else intArrayOf(Color.WHITE,0xFFE8EFFB.toInt(),0xFFD8E3F7.toInt()),null,Shader.TileMode.CLAMP);c.drawPath(shape,p);p.shader=null
        p.style=Paint.Style.STROKE;p.strokeWidth=1.6f
        p.shader=LinearGradient(30f,193f,170f,220f,if(dark)intArrayOf(0xFF557EB7.toInt(),0xFFE0F5FF.toInt(),0xFF476CA8.toInt(),0xFF38C9FF.toInt(),0xFFAD94FF.toInt()) else intArrayOf(0xFF839BCB.toInt(),Color.WHITE,0xFFB2C3E8.toInt()),null,Shader.TileMode.CLAMP);c.drawPath(shape,p);p.shader=null
        p.color=if(dark)0x887CB4EB.toInt() else 0x99FFFFFF.toInt();p.strokeWidth=.7f;c.drawLine(41f,195.5f,159f,195.5f,p)
        p.color=if(dark)0xFF7296BF.toInt() else 0xFF9DAFD2.toInt();p.strokeWidth=.8f;c.drawLine(100f,198f,100f,215f,p)
        text(c,"Mode",67f,211f,12.5f,fg,true)
        val shownMode=modeText.take(12)
        p.typeface=Typeface.create("sans-serif-condensed",Typeface.BOLD);p.textSize=18f
        val modeSize=if(p.measureText(shownMode)>52f) max(7f,18f*52f/p.measureText(shownMode)) else 18f
        text(c,shownMode,133f,213f,modeSize,cyan,true)
    }
    override fun onDraw(c:Canvas){
        super.onDraw(c);val side=min(width.toFloat(),height*200f/224f);if(side<=0f)return
        val pixels=side.toInt().coerceIn(1,1024);val bitmap=face?.takeIf{it.width==pixels}?:buildFace(pixels).also{face=it}
        c.save();c.translate((width-side)/2,(height-side*224f/200f)/2);c.scale(side/200f,side/200f)
        p.shader=null;p.style=Paint.Style.FILL;p.color=Color.WHITE;p.alpha=255;c.drawBitmap(bitmap,null,RectF(0f,0f,200f,200f),p)
        if(target!=null){
            val angle=Math.toRadians(135.0+270.0*shown/12000.0);val (x,y)=point(78f,angle)
            val nx=(-sin(angle)*3.1).toFloat();val ny=(cos(angle)*3.1).toFloat();val back=point(-8f,angle)
            needle.reset();needle.moveTo(x,y);needle.lineTo(100f+nx,100f+ny);needle.lineTo(back.first,back.second);needle.lineTo(100f-nx,100f-ny);needle.close()
            p.style=Paint.Style.FILL;p.color=0xFFFF3155.toInt();p.alpha=255;if(dark)p.setShadowLayer(5f,0f,0f,0xFFFF244D.toInt())
            p.shader=LinearGradient(100f-nx,100f-ny,100f+nx,100f+ny,intArrayOf(0xFFFFF0F3.toInt(),0xFFFF4562.toInt(),0xFFB5092B.toInt()),null,Shader.TileMode.CLAMP);c.drawPath(needle,p);p.clearShadowLayer();p.shader=null
        }
        circle(c,10f,LinearGradient(91f,90f,109f,110f,intArrayOf(0xFFE4F3FF.toInt(),0xFF4E70AA.toInt(),0xFF152743.toInt(),0xFF9BB5DE.toInt()),null,Shader.TileMode.CLAMP))
        circle(c,8.1f,RadialGradient(96f,94f,13f,intArrayOf(0xFF8FAACD.toInt(),0xFF263B61.toInt(),0xFF030B18.toInt()),null,Shader.TileMode.CLAMP))
        text(c,target?.let{String.format(Locale.US,"%.1f",it/1000.0)}?:"—",100f,135f,32f,fg,true)
        text(c,"×1000 r/min",100f,146f,8.6f,soft)
        text(c,"TP "+(throttle?.let{String.format(Locale.US,"%.1f°",it)}?:"—"),100f,170f,12.5f,cyan,true)
        drawModeBadge(c);c.restore()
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
