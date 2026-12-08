// SPDX-License-Identifier: GPL-3.0-only
package com.melody.next.ui

import androidx.compose.foundation.background
import androidx.compose.foundation.clickable
import androidx.compose.foundation.layout.Arrangement
import androidx.compose.foundation.layout.Box
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.layout.RowScope
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.height
import androidx.compose.foundation.layout.navigationBarsPadding
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.layout.size
import androidx.compose.foundation.layout.width
import androidx.compose.foundation.shape.RoundedCornerShape
import androidx.compose.material.icons.Icons
import androidx.compose.material.icons.automirrored.filled.StarHalf
import androidx.compose.material.icons.filled.MoreVert
import androidx.compose.material.icons.filled.Star
import androidx.compose.material.icons.filled.StarOutline
import androidx.compose.material3.AlertDialog
import androidx.compose.material3.ExperimentalMaterial3Api
import androidx.compose.material3.Icon
import androidx.compose.material3.IconButton
import androidx.compose.material3.MaterialTheme
import androidx.compose.material3.ModalBottomSheet
import androidx.compose.material3.OutlinedTextField
import androidx.compose.material3.Text
import androidx.compose.material3.TextButton
import androidx.compose.runtime.Composable
import androidx.compose.runtime.LaunchedEffect
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.remember
import androidx.compose.runtime.saveable.rememberSaveable
import androidx.compose.runtime.setValue
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.draw.clip
import androidx.compose.ui.draw.shadow
import androidx.compose.ui.focus.FocusRequester
import androidx.compose.ui.focus.focusRequester
import androidx.compose.ui.graphics.Color
import androidx.compose.ui.text.font.FontWeight
import androidx.compose.ui.text.style.TextOverflow
import androidx.compose.ui.unit.Dp
import androidx.compose.ui.unit.dp
import androidx.compose.foundation.layout.BoxWithConstraints
import androidx.compose.ui.draw.drawBehind
import androidx.compose.ui.geometry.Size
import androidx.compose.ui.graphics.Brush
import androidx.compose.ui.graphics.lerp
import androidx.compose.ui.graphics.luminance
import androidx.compose.ui.text.style.TextAlign
import androidx.compose.ui.unit.min

/**
 * A track in any list -- an album, a saved list, the queue, Up Next, search:
 * its number (or a small cover, where tracks of many albums sit together),
 * title, length, and what a long press offers in sight. Playing, the number
 * becomes the bars and the title takes the accent; nothing else changes.
 */
@Composable
fun TrackRow(
    number: Int,
    title: String,
    subtitle: String?,
    durationMs: Long,
    playing: Boolean,
    moving: Boolean,
    dimmed: Boolean = false,
    cover: (@Composable () -> Unit)? = null,
    onClick: () -> Unit,
    onLongClick: (() -> Unit)? = null,
    /** The ⋮ that shows what a long press offers; left out where the row has a handle instead. */
    more: Boolean = true,
    trailing: (@Composable () -> Unit)? = null,
) {
    val tones = LocalTones.current
    Row(
        Modifier
            .fillMaxWidth()
            .height(if (subtitle != null || cover != null) 56.dp else 48.dp)
            .combinedClickableCompat(onClick = onClick, onLongClick = onLongClick),
        verticalAlignment = Alignment.CenterVertically,
        horizontalArrangement = Arrangement.spacedBy(12.dp),
    ) {
        if (cover != null) {
            Box(contentAlignment = Alignment.Center) {
                cover()
                if (playing) {
                    Box(
                        Modifier.size(40.dp).clip(RoundedCornerShape(6.dp)).background(MaterialTheme.colorScheme.scrim.copy(alpha = 0.45f)),
                        contentAlignment = Alignment.Center,
                    ) { PlayingBars(moving) }
                }
            }
        } else {
            Box(Modifier.width(24.dp), contentAlignment = Alignment.Center) {
                if (playing) PlayingBars(moving)
                else Text("$number", style = MaterialTheme.typography.bodySmall, color = if (dimmed) tones.faint else tones.muted)
            }
        }
        Column(Modifier.weight(1f)) {
            Text(
                title, style = MaterialTheme.typography.bodyMedium, maxLines = 1, overflow = TextOverflow.Ellipsis,
                color = when {
                    playing -> MaterialTheme.colorScheme.primary
                    dimmed -> tones.muted
                    else -> MaterialTheme.colorScheme.onSurface
                },
            )
            if (subtitle != null) Text(subtitle, style = MaterialTheme.typography.bodySmall, color = tones.muted, maxLines = 1, overflow = TextOverflow.Ellipsis)
        }
        Text(formatTime(durationMs), style = MaterialTheme.typography.bodySmall, color = tones.muted)
        if (onLongClick != null && more) {
            IconButton(onClick = onLongClick, modifier = Modifier.size(36.dp)) {
                Icon(Icons.Default.MoreVert, "More", tint = tones.muted, modifier = Modifier.size(20.dp))
            }
        }
        trailing?.invoke()
    }
}

/**
 * An album's head -- its cover and facts, and what to do with it -- the
 * same for an album in the library and one kept on the phone.
 */
@Composable
fun AlbumHead(
    title: String,
    artist: String,
    facts: String,
    cover: @Composable (Dp) -> Unit,
    colours: CoverColours,
    onArtist: (() -> Unit)? = null,
    rating: (@Composable () -> Unit)? = null,
    actions: @Composable RowScope.() -> Unit,
) {
    val tones = LocalTones.current
    val ground = MaterialTheme.colorScheme.background
    // The sleeve held up against its own colour: the cover's tone around it,
    // fading into the page above and below -- deep on the record-black ground, light on the cream.
    val wash = if (ground.luminance() < 0.5f) colours.ground else lerp(ground, colours.accent, 0.42f)
    val half = lerp(ground, wash, 0.6f)
    BoxWithConstraints(Modifier.fillMaxWidth()) {
        val side = min(maxWidth * 0.68f, 300.dp)
        Column(
            Modifier
                .fillMaxWidth()
                .drawBehind {
                    // Short of the last pixel row, where some GPUs draw the gradient's edge as a bright seam.
                    drawRect(
                        Brush.verticalGradient(0f to ground, 0.3f to wash, 0.6f to half, 1f to ground, endY = size.height - 1f),
                        size = Size(size.width, size.height - 1f),
                    )
                }
                .padding(start = 20.dp, end = 20.dp, top = 20.dp),
            horizontalAlignment = Alignment.CenterHorizontally,
        ) {
            Box(Modifier.shadow(24.dp, RoundedCornerShape(10.dp))) { cover(side) }
            Text(
                title, style = MaterialTheme.typography.headlineSmall, textAlign = TextAlign.Center,
                maxLines = 3, overflow = TextOverflow.Ellipsis, modifier = Modifier.padding(top = 22.dp),
            )
            Text(
                artist, style = MaterialTheme.typography.titleMedium, color = MaterialTheme.colorScheme.primary,
                textAlign = TextAlign.Center, maxLines = 2, overflow = TextOverflow.Ellipsis,
                modifier = Modifier.padding(top = 4.dp).clip(RoundedCornerShape(6.dp))
                    .then(if (onArtist != null) Modifier.clickable(onClick = onArtist) else Modifier)
                    .padding(horizontal = 6.dp, vertical = 2.dp),
            )
            Row(Modifier.padding(top = 2.dp), verticalAlignment = Alignment.CenterVertically, horizontalArrangement = Arrangement.spacedBy(10.dp)) {
                Text(facts, style = MaterialTheme.typography.bodySmall, color = tones.muted)
                rating?.invoke()
            }
            Row(
                Modifier.fillMaxWidth().padding(top = 14.dp, bottom = 8.dp),
                horizontalArrangement = Arrangement.spacedBy(10.dp),
                verticalAlignment = Alignment.CenterVertically,
                content = actions,
            )
        }
    }
}

/**
 * A rating shown small -- in a head, beside a title -- that opens a picker
 * with stars a thumb can hit when tapped.
 */
@Composable
fun RatingStars(
    rating: Int,
    title: String,
    onRate: (Int) -> Unit,
    starSize: Dp = 16.dp,
    tint: Color = MaterialTheme.colorScheme.primary,
    idle: Color = MaterialTheme.colorScheme.onSurfaceVariant.copy(alpha = 0.6f),
) {
    var picking by remember { mutableStateOf(false) }
    Row(
        Modifier.clip(RoundedCornerShape(6.dp)).clickable { picking = true }.padding(vertical = 6.dp),
        verticalAlignment = Alignment.CenterVertically,
    ) {
        for (star in 1..5) {
            Icon(
                when {
                    rating >= star * 2 -> Icons.Default.Star
                    rating == star * 2 - 1 -> Icons.AutoMirrored.Filled.StarHalf
                    else -> Icons.Default.StarOutline
                },
                contentDescription = null,
                tint = if (rating >= star * 2 - 1) tint else idle,
                modifier = Modifier.size(starSize + 4.dp).padding(2.dp),
            )
        }
    }
    if (picking) RatingSheet(title, rating, onRate = { onRate(it); picking = false }) { picking = false }
}

/** Five large stars, a half on each star's left side, and a way to clear them. */
@OptIn(ExperimentalMaterial3Api::class)
@Composable
fun RatingSheet(title: String, rating: Int, onRate: (Int) -> Unit, onDismiss: () -> Unit) {
    ModalBottomSheet(onDismissRequest = onDismiss) {
        Column(Modifier.navigationBarsPadding().padding(start = 24.dp, end = 24.dp, bottom = 16.dp)) {
            Text(title, style = MaterialTheme.typography.titleMedium, fontWeight = FontWeight.Bold, maxLines = 1, overflow = TextOverflow.Ellipsis)
            Text(
                if (rating == 0) "Not rated" else "%.1f stars".format(rating / 2.0).replace(".0 ", " "),
                style = MaterialTheme.typography.bodySmall, color = LocalTones.current.muted,
            )
            Box(Modifier.fillMaxWidth().padding(vertical = 16.dp), contentAlignment = Alignment.Center) {
                RatingBar(rating, onRate = onRate, starSize = 44.dp)
            }
            Row(Modifier.fillMaxWidth(), horizontalArrangement = Arrangement.End) {
                if (rating > 0) TextButton(onClick = { onRate(0) }) { Text("Clear") }
                TextButton(onClick = onDismiss) { Text("Done") }
            }
        }
    }
}

/** A name asked for: a new list's, a list renamed, the queue saved. */
@Composable
fun NameDialog(title: String, initial: String = "", confirm: String = "Save", onDone: (String) -> Unit, onDismiss: () -> Unit) {
    var name by rememberSaveable { mutableStateOf(initial) }
    val focus = remember { FocusRequester() }
    LaunchedEffect(Unit) { focus.requestFocus() }
    AlertDialog(
        onDismissRequest = onDismiss,
        title = { Text(title) },
        text = {
            OutlinedTextField(
                value = name, onValueChange = { name = it }, singleLine = true, label = { Text("Name") },
                modifier = Modifier.fillMaxWidth().focusRequester(focus),
            )
        },
        confirmButton = { TextButton(onClick = { onDone(name.trim()) }, enabled = name.isNotBlank()) { Text(confirm) } },
        dismissButton = { TextButton(onClick = onDismiss) { Text("Cancel") } },
    )
}
