package com.ecupro.nativeapp
import android.content.Context
import android.graphics.Color
import android.graphics.Typeface
import android.graphics.drawable.GradientDrawable
import android.widget.LinearLayout
import android.widget.TextView
import android.view.Gravity
import org.json.JSONObject

/** Physical column order is never wrapped; narrow screens scroll the drawing. */
class PinGrid(context:Context, p:JSONObject, colors:Map<String,Int>):LinearLayout(context){
    private fun dp(n:Int)=(n*resources.displayMetrics.density+.5f).toInt()
    init {
        orientation=VERTICAL
        val columns=p.getInt("columns");val total=p.getInt("total");val alpha=p.optBoolean("alpha");val reverse=p.optBoolean("reversed");val roles=p.getJSONObject("pins")
        val min=dp(if(alpha)32 else 23);val available=resources.displayMetrics.widthPixels-dp(64)
        val cell=((available-dp(2)*(columns-1))/columns).coerceIn(min,dp(44))
        for(start in 1..total step columns){val row=LinearLayout(context);val nums=(start..minOf(start+columns-1,total)).toList().let{if(reverse)it.reversed()else it};for(n in nums){val role=colors.keys.firstOrNull{key->roles.optJSONArray(key)?.let{a->(0 until a.length()).any{a.getInt(it)==n}}==true};val color=role?.let{colors[it]}?:0xffcfd5da.toInt();val label=if(alpha)"A$n" else "$n";val t=TextView(context).apply{text=label;textSize=12f;setTypeface(null,Typeface.BOLD);gravity=Gravity.CENTER;setTextColor(if(role in listOf("GND","CAN-H","IMMO","12V","12V B+"))Color.WHITE else 0xff101010.toInt());contentDescription="Pin $label ${role.orEmpty()}";background=GradientDrawable().apply{setColor(color);cornerRadius=dp(4).toFloat()}};row.addView(t,LayoutParams(cell, maxOf(cell,dp(26))).apply{marginEnd=dp(2)})};addView(row,LayoutParams(-2,-2).apply{bottomMargin=dp(2)})}
    }
}
