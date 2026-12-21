package com.melody.next.ui

import androidx.compose.animation.Crossfade
import androidx.compose.animation.core.tween
import androidx.compose.foundation.Canvas
import androidx.compose.foundation.Image
import androidx.compose.foundation.background
import androidx.compose.foundation.border
import androidx.compose.foundation.clickable
import androidx.compose.foundation.layout.Arrangement
import androidx.compose.foundation.layout.Box
import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.layout.fillMaxSize
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.layout.size
import androidx.compose.foundation.layout.widthIn
import androidx.compose.foundation.shape.CircleShape
import androidx.compose.foundation.shape.RoundedCornerShape
import androidx.compose.material.icons.Icons
import androidx.compose.material.icons.automirrored.filled.StarHalf
import androidx.compose.material.icons.filled.PhoneAndroid
import androidx.compose.material.icons.filled.Speaker
import androidx.compose.material.icons.filled.Star
import androidx.compose.material.icons.filled.StarOutline
import androidx.compose.material3.Icon
import androidx.compose.material3.LocalContentColor
import androidx.compose.material3.MaterialTheme
import androidx.compose.material3.minimumInteractiveComponentSize
import androidx.compose.material3.Text
import androidx.compose.runtime.Composable
import androidx.compose.runtime.LaunchedEffect
import androidx.compose.runtime.collectAsState
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.remember
import androidx.compose.runtime.setValue
import androidx.compose.ui.Alignment
import androidx.compose.ui.BiasAlignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.graphics.drawscope.Stroke
import androidx.compose.ui.graphics.Color
import androidx.compose.ui.graphics.ImageBitmap
import androidx.compose.ui.draw.clip
import androidx.compose.ui.layout.ContentScale
import androidx.compose.ui.platform.LocalDensity
import androidx.compose.ui.text.font.FontWeight
import androidx.compose.ui.text.style.TextOverflow
import androidx.compose.ui.unit.Dp
import androidx.compose.ui.unit.dp
import androidx.compose.ui.unit.sp
import com.melody.next.CoverKey
import com.melody.next.MelodyApp
import com.melody.next.engine.EngineClient

/** A null engine means an offline album playing on this phone. */
@Composable
fun OutputButton(
    engine: EngineClient?,
    onClick: () -> Unit,
    modifier: Modifier = Modifier,
    tint: Color = MaterialTheme.colorScheme.primary,
) {
    val speaker = if (engine == null) "This phone" else {
        val outputs by engine.outputs.collectAsState()
        outputs.firstOrNull { it.selected }?.name ?: "Outputs"
    }
    Row(
        modifier.widthIn(max = 160.dp).minimumInteractiveComponentSize()
            .clip(RoundedCornerShape(18.dp)).background(LocalContentColor.current.copy(alpha = 0.08f))
            .clickable(onClick = onClick).padding(horizontal = 10.dp, vertical = 8.dp),
        verticalAlignment = Alignment.CenterVertically,
        horizontalArrangement = Arrangement.spacedBy(6.dp),
    ) {
        Icon(if (engine == null) Icons.Default.PhoneAndroid else Icons.Default.Speaker, "Output", Modifier.size(18.dp), tint = tint)
        Text(speaker, style = MaterialTheme.typography.labelLarge, maxLines = 1, overflow = TextOverflow.Ellipsis)
    }
}

/**
 * A cover, asked of the engine at the size it is shown -- in pixels, so a
 * dense screen gets a sharp one and a list row gets no more than it needs.
 */
@Composable
fun Cover(key: CoverKey?, size: Dp, modifier: Modifier = Modifier, corner: Dp = 8.dp, covers: com.melody.next.Covers = MelodyApp.instance.covers) {
    val pixels = with(LocalDensity.current) { size.roundToPx() }
    // A few sizes rather than every size: each is fetched and kept apart.
    val asked = when {
        pixels <= 128 -> 128
        pixels <= 256 -> 256
        pixels <= 512 -> 512
        else -> 1024
    }
    var image by remember(key, asked, covers) { mutableStateOf(key?.let { covers.cached(it, asked) }) }
    // Asked again once connected: a cover asked for while the app was
    // still connecting -- the mini player's, at start -- found no engine.
    val connected = covers.client.connection.collectAsState().value is com.melody.next.engine.ConnectionState.Connected
    LaunchedEffect(key, asked, connected, covers) {
        if (key != null && image == null) image = covers.load(key, asked)
    }
    CoverImage(image, size, corner, modifier)
}

@Composable
fun CoverImage(image: ImageBitmap?, size: Dp, corner: Dp, modifier: Modifier = Modifier) {
    Crossfade(
        targetState = image,
        modifier = modifier.size(size).clip(RoundedCornerShape(corner)).background(MaterialTheme.colorScheme.surfaceVariant),
        animationSpec = tween(180),
        label = "Cover art",
    ) { shown ->
        if (shown != null) Image(shown, null, contentScale = ContentScale.Crop, modifier = Modifier.fillMaxSize())
        else NoCover()
    }
}

/**
 * Circular artist photo from the engine's local/cached artist artwork, falling
 * back to circular initials when the artist has no photo yet.
 */
@Composable
fun ArtistAvatar(
    artist: String,
    size: Dp,
    modifier: Modifier = Modifier,
    covers: com.melody.next.Covers = MelodyApp.instance.covers,
) {
    val clean = artist.trim()
    val key = remember(clean) { if (clean.isEmpty()) null else CoverKey(artist = clean) }
    val pixels = with(LocalDensity.current) { size.roundToPx() }
    val asked = if (pixels <= 128) 128 else 256
    val revision by covers.artistRevision.collectAsState()
    val connected = covers.client.connection.collectAsState().value is com.melody.next.engine.ConnectionState.Connected
    var image by remember(key, asked, revision, covers) { mutableStateOf(key?.let { covers.cached(it, asked) }) }
    LaunchedEffect(key, asked, connected, revision, covers) {
        if (key != null && image == null) image = covers.load(key, asked)
    }
    val rim = MaterialTheme.colorScheme.onSurface.copy(alpha = 0.12f)
    Box(
        modifier
            .size(size)
            .clip(CircleShape)
            .background(LocalTones.current.raised)
            .border(1.dp, rim, CircleShape),
        contentAlignment = Alignment.Center,
    ) {
        val shown = image
        if (shown != null) {
            Image(
                shown,
                contentDescription = null,
                contentScale = ContentScale.Crop,
                alignment = BiasAlignment(0f, -0.35f),
                modifier = Modifier.fillMaxSize(),
            )
        } else {
            val initials = remember(clean) { artistInitials(clean) }
            Text(
                initials,
                fontSize = (size.value * 0.36f).coerceAtLeast(11f).sp,
                fontWeight = FontWeight.SemiBold,
                color = LocalTones.current.muted,
                maxLines = 1,
            )
        }
    }
}

private fun artistInitials(name: String): String {
    val out = StringBuilder(2)
    for (ch in name) {
        if (ch.isLetterOrDigit()) {
            out.append(ch.uppercaseChar())
            if (out.length == 2) break
        }
    }
    return out.toString()
}

/**
 * Where an album has no cover: a record, as Melody's icon has one -- black,
 * its grooves, the orange label -- lying in its sleeve.
 */
@Composable
fun NoCover(modifier: Modifier = Modifier) {
    Canvas(modifier.fillMaxSize()) {
        val radius = size.minDimension / 2 * 0.84f
        drawCircle(Color(0xFF201F1D), radius)
        val groove = Stroke(width = (radius * 0.012f).coerceAtLeast(1f))
        listOf(0.86f, 0.74f, 0.62f, 0.5f).forEach { drawCircle(Color(0xFF3A3835), radius * it, style = groove) }
        drawCircle(Color(0xFFF15A13), radius * 0.3f)
        drawCircle(Color(0xFFF6EEDC), radius * 0.045f)
    }
}

/** Five stars over the engine's 0-10 rating; a tap on a star's left half sets a half. */
@Composable
fun RatingBar(
    rating: Int,
    onRate: (Int) -> Unit,
    starSize: Dp = 28.dp,
    tint: androidx.compose.ui.graphics.Color = MaterialTheme.colorScheme.primary,
    idle: androidx.compose.ui.graphics.Color = MaterialTheme.colorScheme.onSurfaceVariant.copy(alpha = 0.6f),
) {
    Row(verticalAlignment = Alignment.CenterVertically) {
        for (star in 1..5) {
            val full = rating >= star * 2
            val half = !full && rating == star * 2 - 1
            Box(Modifier.size(starSize + 6.dp), contentAlignment = Alignment.Center) {
                Icon(
                    when {
                        full -> Icons.Default.Star
                        half -> Icons.AutoMirrored.Filled.StarHalf
                        else -> Icons.Default.StarOutline
                    },
                    contentDescription = "$star stars",
                    tint = if (full || half) tint else idle,
                    modifier = Modifier.size(starSize),
                )
                // Two halves: the left one gives a half star, the right one a
                // whole; tapping what is already set clears it.
                Row(Modifier.fillMaxSize()) {
                    for (value in listOf(star * 2 - 1, star * 2)) {
                        Box(
                            Modifier
                                .weight(1f)
                                .fillMaxSize()
                                .clickable { onRate(if (rating == value) 0 else value) }
                        )
                    }
                }
            }
        }
    }
}

fun formatTime(ms: Long): String {
    if (ms < 0) return "–:––"
    val seconds = ms / 1000
    val hours = seconds / 3600
    return if (hours > 0) "%d:%02d:%02d".format(hours, (seconds / 60) % 60, seconds % 60)
    else "%d:%02d".format(seconds / 60, seconds % 60)
}

/** "3 hours ago", "yesterday" -- how the newest albums say when they came. */
fun formatAdded(addedSeconds: Long, nowSeconds: Long = System.currentTimeMillis() / 1000): String {
    if (addedSeconds <= 0) return ""
    val minutes = (nowSeconds - addedSeconds).coerceAtLeast(0) / 60
    return when {
        minutes < 1 -> "just now"
        minutes < 60 -> "$minutes min ago"
        minutes < 60 * 24 -> "${minutes / 60} h ago"
        minutes < 60 * 48 -> "yesterday"
        minutes < 60 * 24 * 30 -> "${minutes / (60 * 24)} days ago"
        minutes < 60 * 24 * 365 -> "${minutes / (60 * 24 * 30)} months ago"
        else -> "${minutes / (60 * 24 * 365)} years ago"
    }
}
