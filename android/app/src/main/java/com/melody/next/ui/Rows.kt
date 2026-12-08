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
    onArtist: (() -> Unit)? = null,
    rating: (@Composable () -> Unit)? = null,
    actions: @Composable RowScope.() -> Unit,
) {
    val tones = LocalTones.current
    Column(Modifier.fillMaxWidth().padding(top = 4.dp)) {
        Row(verticalAlignment = Alignment.Bottom, horizontalArrangement = Arrangement.spacedBy(16.dp)) {
            Box(Modifier.shadow(18.dp, RoundedCornerShape(12.dp))) { cover(148.dp) }
            Column(Modifier.padding(bottom = 4.dp), verticalArrangement = Arrangement.spacedBy(4.dp)) {
                Text(title, style = MaterialTheme.typography.headlineSmall, maxLines = 3, overflow = TextOverflow.Ellipsis)
                Text(
                    artist, style = MaterialTheme.typography.bodyMedium, color = tones.secondary,
                    modifier = if (onArtist != null) Modifier.clickable(onClick = onArtist) else Modifier,
                )
                Text(facts, style = MaterialTheme.typography.bodySmall, color = tones.muted)
                rating?.invoke()
            }
        }
        Row(
            Modifier.padding(top = 18.dp, bottom = 10.dp),
            horizontalArrangement = Arrangement.spacedBy(10.dp),
            verticalAlignment = Alignment.CenterVertically,
            content = actions,
        )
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
