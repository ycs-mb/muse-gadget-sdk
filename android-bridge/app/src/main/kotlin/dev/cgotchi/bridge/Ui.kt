package dev.cgotchi.bridge

import android.app.Activity
import android.app.AlertDialog
import android.widget.Button
import android.widget.LinearLayout
import android.widget.ScrollView
import android.widget.TextView

/** The two screens are a single padded column each; these are all the widgets they need. */
fun Activity.screen(): LinearLayout {
    val pad = (16 * resources.displayMetrics.density).toInt()
    val column = LinearLayout(this).apply {
        orientation = LinearLayout.VERTICAL
        setPadding(pad, pad, pad, pad)
    }
    setContentView(ScrollView(this).apply {
        fitsSystemWindows = true
        addView(column)
    })
    return column
}

fun LinearLayout.text(value: CharSequence, size: Float = 16f): TextView = TextView(context).also {
    it.text = value
    it.textSize = size
    it.setPadding(0, 8, 0, 8)
    addView(it)
}

fun LinearLayout.button(label: String, action: () -> Unit): Button = Button(context).also {
    it.text = label
    it.setOnClickListener { action() }
    addView(it)
}

fun Activity.confirm(title: String, message: String, yes: String, action: () -> Unit) {
    AlertDialog.Builder(this)
        .setTitle(title)
        .setMessage(message)
        .setPositiveButton(yes) { _, _ -> action() }
        .setNegativeButton("Cancel", null)
        .show()
}
