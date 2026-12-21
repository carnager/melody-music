// SPDX-License-Identifier: GPL-3.0-only
package com.melody.next.ui

import androidx.compose.foundation.clickable
import androidx.compose.foundation.layout.Arrangement
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.heightIn
import androidx.compose.foundation.layout.navigationBarsPadding
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.layout.size
import androidx.compose.foundation.rememberScrollState
import androidx.compose.foundation.shape.RoundedCornerShape
import androidx.compose.foundation.verticalScroll
import androidx.compose.material.icons.Icons
import androidx.compose.material.icons.automirrored.filled.ArrowBack
import androidx.compose.material.icons.filled.CheckCircle
import androidx.compose.material.icons.filled.ExpandLess
import androidx.compose.material.icons.filled.Pause
import androidx.compose.material.icons.filled.PhoneAndroid
import androidx.compose.material.icons.filled.PlayArrow
import androidx.compose.material.icons.filled.Speaker
import androidx.compose.material.icons.filled.Stop
import androidx.compose.material.icons.filled.SwapHoriz
import androidx.compose.material.icons.filled.Wifi
import androidx.compose.material3.AlertDialog
import androidx.compose.material3.ExperimentalMaterial3Api
import androidx.compose.material3.FilledTonalButton
import androidx.compose.material3.Icon
import androidx.compose.material3.IconButton
import androidx.compose.material3.MaterialTheme
import androidx.compose.material3.ModalBottomSheet
import androidx.compose.material3.Surface
import androidx.compose.material3.Text
import androidx.compose.material3.TextButton
import androidx.compose.material3.rememberModalBottomSheetState
import androidx.compose.runtime.Composable
import androidx.compose.runtime.LaunchedEffect
import androidx.compose.runtime.collectAsState
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.remember
import androidx.compose.runtime.setValue
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.platform.LocalConfiguration
import androidx.compose.ui.text.font.FontWeight
import androidx.compose.ui.text.style.TextOverflow
import androidx.compose.ui.unit.dp
import com.melody.next.engine.EngineClient
import com.melody.next.engine.Output

private fun Output.label(phone: String, local: String = "This phone") = if (isThisPhone(phone)) local else name

internal fun Output.speakerLabel(phone: String) = label(phone) + if (online) "" else " (offline)"

private fun Output.symbol(phone: String) = when {
    local -> Icons.Default.Speaker
    isThisPhone(phone) -> Icons.Default.PhoneAndroid
    else -> Icons.Default.Wifi
}

private fun Output.description() = when {
    !occupied -> "Ready"
    track.isEmpty() -> "Queued tracks"
    status == "playing" -> track
    status == "paused" -> "Paused · $track"
    else -> "Queued · $track"
}

@Composable
internal fun SpeakerButton(output: Output?, phone: String, onOpen: () -> Unit, idle: Boolean = false) {
    Row(
        Modifier.fillMaxWidth().clickable(onClick = onOpen).heightIn(min = if (idle) 48.dp else 40.dp)
            .padding(horizontal = 12.dp),
        horizontalArrangement = Arrangement.spacedBy(6.dp, if (idle) Alignment.CenterHorizontally else Alignment.Start),
        verticalAlignment = Alignment.CenterVertically,
    ) {
        Icon(output?.symbol(phone) ?: Icons.Default.Speaker, null, Modifier.size(18.dp))
        val label = when {
            output == null -> "Choose a speaker"
            idle && output.online -> "Play on ${output.label(phone, "this phone")}"
            else -> output.speakerLabel(phone)
        }
        Text(label,
            style = MaterialTheme.typography.labelLarge, fontWeight = FontWeight.Bold,
            maxLines = 1, overflow = TextOverflow.Ellipsis, modifier = Modifier.weight(1f, fill = false))
        Icon(Icons.Default.ExpandLess, null, Modifier.size(18.dp))
    }
}

@Composable
private fun SpeakerRow(
    engine: EngineClient, output: Output, phone: String, moving: Boolean = false, onClick: () -> Unit,
) {
    val label = output.label(phone)
    val color = if (output.selected) MaterialTheme.colorScheme.primary else MaterialTheme.colorScheme.onSurface
    Row(Modifier.fillMaxWidth().padding(end = 4.dp), verticalAlignment = Alignment.CenterVertically) {
        Row(
            Modifier.weight(1f).clickable(onClickLabel = if (moving) "Move here" else "Control $label", onClick = onClick)
                .heightIn(min = 54.dp).padding(horizontal = 12.dp, vertical = 6.dp),
            verticalAlignment = Alignment.CenterVertically, horizontalArrangement = Arrangement.spacedBy(10.dp),
        ) {
            Icon(output.symbol(phone), null, Modifier.size(20.dp), tint = color)
            Column(Modifier.weight(1f)) {
                Text(output.speakerLabel(phone), color = color, style = MaterialTheme.typography.bodyMedium,
                    fontWeight = FontWeight.Bold, maxLines = 1, overflow = TextOverflow.Ellipsis)
                Text(output.description(), style = MaterialTheme.typography.bodySmall, color = LocalTones.current.secondary,
                    maxLines = 1, overflow = TextOverflow.Ellipsis)
            }
            if (output.selected) Icon(Icons.Default.CheckCircle, "Controlling", Modifier.size(18.dp), tint = color)
        }
        if (!moving && output.online && output.hasTransport) {
            val playing = output.status == "playing"
            IconButton(onClick = { engine.roomTransport(output) }) {
                Icon(if (playing) Icons.Default.Pause else Icons.Default.PlayArrow,
                    if (playing) "Pause $label" else "Resume $label")
            }
            IconButton(onClick = { engine.roomTransport(output, stop = true) }) {
                Icon(Icons.Default.Stop, "Stop $label")
            }
        }
    }
}

@Composable
internal fun OtherSpeakers(engine: EngineClient, outputs: List<Output>, phone: String, onOpen: () -> Unit) {
    val others = outputs.filter { it.online && !it.selected && it.hasTransport }
    if (others.isEmpty()) return
    Surface(
        modifier = Modifier.padding(horizontal = 10.dp, vertical = 2.dp),
        shape = RoundedCornerShape(16.dp), color = MaterialTheme.colorScheme.surfaceContainer,
    ) {
        if (others.size > 2 || LocalConfiguration.current.screenHeightDp < 480) {
            TextButton(onClick = onOpen, modifier = Modifier.fillMaxWidth()) {
                Icon(Icons.Default.Speaker, null)
                Text(if (others.size == 1) others.first().label(phone) else "${others.size} other speakers",
                    modifier = Modifier.padding(horizontal = 8.dp))
                Icon(Icons.Default.ExpandLess, null)
            }
        } else {
            Column {
                others.forEach { output ->
                    SpeakerRow(engine, output, phone) { engine.selectOutput(output) }
                }
            }
        }
    }
}

@OptIn(ExperimentalMaterial3Api::class)
@Composable
fun OutputsSheet(engine: EngineClient, phone: String, onDismiss: () -> Unit) {
    val known by engine.outputs.collectAsState()
    val outputs = known.filter(Output::showInSelector)
    val source = outputs.firstOrNull { it.selected }
    val destinations = outputs.filter { it.online && !it.selected }
    var moving by remember(engine, source?.id) { mutableStateOf(false) }
    var review by remember(engine, source?.id) { mutableStateOf<Pair<Output, Output>?>(null) }
    LaunchedEffect(outputs) {
        if (source?.occupied != true || destinations.isEmpty()) moving = false
        val (from, to) = review ?: return@LaunchedEffect
        if (source?.stamp != from.stamp || destinations.none { it.id == to.id && it.stamp == to.stamp }) review = null
    }
    fun choose(output: Output, from: Output? = null) {
        engine.selectOutput(output, from)
        onDismiss()
    }

    ModalBottomSheet(onDismissRequest = onDismiss, sheetState = rememberModalBottomSheetState(skipPartiallyExpanded = true)) {
        Column(Modifier.navigationBarsPadding().verticalScroll(rememberScrollState()).padding(horizontal = 12.dp, vertical = 8.dp)) {
            Row(verticalAlignment = Alignment.CenterVertically) {
                if (moving) IconButton(onClick = { moving = false }) { Icon(Icons.AutoMirrored.Filled.ArrowBack, "Back") }
                Text(if (moving) "Move music to…" else "Speakers", style = MaterialTheme.typography.titleLarge,
                    fontWeight = FontWeight.ExtraBold, modifier = Modifier.padding(horizontal = 12.dp))
            }
            Text(when {
                moving -> "From ${source?.label(phone, "this phone")}"
                outputs.isEmpty() -> "No speakers online"
                else -> "Tap a speaker to control it. Music stays where it is."
            }, color = LocalTones.current.secondary, style = MaterialTheme.typography.bodySmall,
                modifier = Modifier.padding(horizontal = 12.dp, vertical = 8.dp))
            if (!moving && source?.occupied == true && destinations.isNotEmpty()) {
                FilledTonalButton(onClick = { moving = true }, modifier = Modifier.fillMaxWidth()) {
                    Icon(Icons.Default.SwapHoriz, null)
                    Text("Move music from ${source.label(phone, "this phone")}", modifier = Modifier.padding(start = 8.dp),
                        maxLines = 1, overflow = TextOverflow.Ellipsis)
                }
            }
            for (output in if (moving) destinations else outputs) {
                SpeakerRow(engine, output, phone, moving) {
                    if (!moving) choose(output)
                    else if (source != null && source.occupied) {
                        if (output.occupied) review = source to output else choose(output, source)
                    }
                }
            }
        }
    }

    review?.let { (from, to) ->
        AlertDialog(
            onDismissRequest = { review = null },
            title = { Text("Swap queues?") },
            text = { Text("${to.label(phone)} · ${to.description()}\n\nThis queue will wait paused on ${from.label(phone, "this phone")}.") },
            confirmButton = { TextButton(onClick = { choose(to, from) }) { Text("Move here") } },
            dismissButton = { TextButton(onClick = { review = null }) { Text("Cancel") } },
        )
    }
}
