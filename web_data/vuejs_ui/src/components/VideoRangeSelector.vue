<script setup>
import { computed, ref } from 'vue'
import { api } from '../api.js'

const props = defineProps({
    video: { type: String, required: true },
    modelValue: { type: Object, required: true },
})
const emit = defineEmits(['update:modelValue'])
const player = ref(null)
const duration = ref(0)
const position = ref(0)
const previewError = ref('')
const selectionError = ref('')
const ranges = computed(() => props.modelValue.ranges)
const start = computed(() => props.modelValue.start_ms)
const selectedMode = computed(() => props.modelValue.mode === 'segments')
const selectedDuration = computed(() => ranges.value.reduce((total, r) => total + r.end_ms - r.start_ms, 0))
const playable = computed(() => duration.value > 0 && !previewError.value)
const maxTime = 604800000
const maxRanges = 128

function time(ms)
{
    const n = Math.max(0, Math.round(ms))
    const h = Math.floor(n / 3600000)
    const m = Math.floor(n / 60000) % 60
    const s = Math.floor(n / 1000) % 60
    const pad = (v, width = 2) => String(v).padStart(width, '0')
    return (h ? pad(h) + ':' : '') + pad(m) + ':' + pad(s) + '.' + pad(n % 1000, 3)
}

function syncDuration(event)
{
    const d = event.target.duration
    duration.value = Number.isFinite(d) && d > 0 ? Math.round(d * 1000) : 0
    if (duration.value > 0) previewError.value = ''
    syncPosition(event)
}

function syncPosition(event)
{
    position.value = Math.min(duration.value, Math.max(0, Math.round(event.target.currentTime * 1000)))
}

function seek(ms)
{
    if (!playable.value || !player.value || !Number.isFinite(ms)) return
    position.value = Math.min(duration.value, Math.max(0, Math.round(ms)))
    player.value.currentTime = position.value / 1000
}

function update(patch)
{
    emit('update:modelValue', { ...props.modelValue, ...patch })
    selectionError.value = ''
}

function markStart()
{
    if (!playable.value || position.value >= duration.value || position.value >= maxTime) return
    update({ mode: 'segments', start_ms: position.value })
}

function markEnd()
{
    if (!playable.value || start.value === null || position.value <= start.value) return
    if (position.value > maxTime)
    {
        selectionError.value = 'Selected times must be within the first seven days.'
        return
    }
    const ordered = [...ranges.value, { start_ms: start.value, end_ms: position.value }]
        .sort((a, b) => a.start_ms - b.start_ms)
    const merged = []
    for (const interval of ordered)
    {
        const previous = merged.at(-1)
        if (previous && interval.start_ms <= previous.end_ms)
        {
            previous.end_ms = Math.max(previous.end_ms, interval.end_ms)
        }
        else
        {
            merged.push({ ...interval })
        }
    }
    if (merged.length > maxRanges)
    {
        selectionError.value = 'Select at most 128 intervals.'
        return
    }
    update({ mode: 'segments', start_ms: null, ranges: merged })
}

function rangeStyle(range)
{
    return {
        left: range.start_ms / duration.value * 100 + '%',
        width: (range.end_ms - range.start_ms) / duration.value * 100 + '%',
    }
}
</script>

<template>
    <div v-if="video" class="video-range-selector">
        <video ref="player" class="extract-video" :src="api.video(video)"
            controls muted playsinline preload="metadata" aria-label="Source video preview"
            @loadedmetadata="syncDuration" @durationchange="syncDuration" @timeupdate="syncPosition"
            @seeking="syncPosition" @seeked="syncPosition" @error="previewError = 'This video format could not be played by the browser. You can still extract the entire video.'"></video>
        <p v-if="previewError" class="field-note warning" role="status">{{ previewError }}</p>
        <template v-if="playable">
            <div class="range-timeline">
                <div class="timeline-track" aria-hidden="true">
                    <template v-if="selectedMode">
                        <div v-for="(range, i) in ranges" :key="range.start_ms" class="timeline-segment"
                            :style="rangeStyle(range)" :title="time(range.start_ms) + ' – ' + time(range.end_ms)">{{ i + 1 }}</div>
                        <div v-if="start !== null && position > start" class="timeline-pending"
                            :style="rangeStyle({ start_ms: start, end_ms: position })"></div>
                        <div v-if="start !== null" class="timeline-start" :style="{ left: start / duration * 100 + '%' }"></div>
                    </template>
                </div>
                <input class="timeline-scrubber" type="range" min="0" :max="duration" step="1"
                    :value="position" aria-label="Video timeline" :aria-valuetext="time(position)"
                    @input="seek(Number($event.target.value))">
            </div>
            <div class="timeline-times">
                <strong>{{ time(position) }}</strong><span>{{ time(duration) }}</span>
            </div>
        </template>
        <div class="range-mode" aria-label="Extraction mode">
            <button type="button" class="secondary small-button" :aria-pressed="!selectedMode"
                :class="{ 'range-active': !selectedMode }" @click="update({ mode: 'all', start_ms: null })">Entire video</button>
            <button type="button" class="secondary small-button" :aria-pressed="selectedMode"
                :class="{ 'range-active': selectedMode }" @click="update({ mode: 'segments' })">Selected segments</button>
        </div>
        <div v-if="selectedMode" class="range-controls">
            <div class="mark-actions">
                <button type="button" class="secondary small-button" :disabled="!playable || position >= duration || position >= maxTime" @click="markStart">Mark start</button>
                <button type="button" class="primary small-button" :disabled="!playable || start === null || position <= start" @click="markEnd">Mark end &amp; add</button>
                <button v-if="start !== null" type="button" class="text-button" @click="update({ start_ms: null })">Cancel start</button>
            </div>
            <p class="field-note" role="status" v-if="start !== null">Start: {{ time(start) }}. Seek to the end of the segment, then mark end.</p>
            <p class="field-note" v-else-if="!ranges.length">Seek to the beginning of a segment, mark start, then mark its end. Repeat for other segments.</p>
            <p v-if="selectionError" class="field-note warning" role="alert">{{ selectionError }}</p>
            <div v-if="ranges.length" class="selection-list">
                <div class="selected-summary">
                    <strong>{{ ranges.length }} selected segment(s) · {{ time(selectedDuration) }}</strong>
                    <button type="button" class="text-button" @click="update({ ranges: [], start_ms: null })">Clear segments</button>
                </div>
                <div v-for="(range, i) in ranges" :key="range.start_ms" class="range-row">
                    <span class="range-index">{{ i + 1 }}</span>
                    <button type="button" class="text-button range-time" :disabled="!playable" @click="seek(range.start_ms)">{{ time(range.start_ms) }}</button>
                    <span class="muted">–</span>
                    <button type="button" class="text-button range-time" :disabled="!playable" @click="seek(range.end_ms)">{{ time(range.end_ms) }}</button>
                    <span class="range-length muted">{{ time(range.end_ms - range.start_ms) }}</span>
                    <button type="button" class="secondary small-button range-remove"
                        :aria-label="'Remove segment ' + (i + 1)" @click="update({ ranges: ranges.filter((_, j) => j !== i) })">×</button>
                </div>
                <p class="field-note">Only marked intervals are extracted (end time excluded), in timeline order. Output frames start at 0 with no gaps.</p>
            </div>
        </div>
    </div>
</template>

<style scoped>
.video-range-selector { display: grid; gap: 10px; min-width: 0; }
.extract-video { display: block; width: 100%; max-height: 390px; aspect-ratio: 16/9; object-fit: contain; background: #090e15; border: 1px solid #29323d; border-radius: 8px; }
.range-timeline { position: relative; height: 36px; margin: 0 11px; }
.timeline-track { position: absolute; top: 8px; bottom: 8px; inset-inline: 0; background: #303b48; border-radius: 4px; }
.timeline-segment { position: absolute; height: 100%; min-width: 2px; background: #78cdaa; border: 1px solid #a9e7ce; color: #142c26; font-size: 11px; font-weight: 700; text-align: center; line-height: 18px; overflow: hidden; }
.timeline-pending { position: absolute; height: 100%; background: #eebc7555; border: 1px dashed #eebc75; }
.timeline-start { position: absolute; height: 28px; top: -4px; border-left: 2px solid #eebc75; }
.timeline-scrubber { appearance: none; -webkit-appearance: none; position: absolute; inset: 0 -11px; width: calc(100% + 22px); height: 36px; padding: 0; margin: 0; border: 0; background: transparent; cursor: pointer; }
.timeline-scrubber::-webkit-slider-runnable-track { background: transparent; height: 36px; }
.timeline-scrubber::-webkit-slider-thumb { appearance: none; -webkit-appearance: none; background: #e7f7f1; height: 26px; width: 12px; border-radius: 3px; border: 2px solid #5c9f88; margin-top: 5px; box-shadow: 0 1px 3px #0009; }
.timeline-scrubber::-moz-range-track { background: transparent; }
.timeline-scrubber::-moz-range-thumb { background: #e7f7f1; height: 22px; width: 8px; border: 2px solid #5c9f88; border-radius: 3px; }
.timeline-times { display: flex; justify-content: space-between; font-size: 12px; font-variant-numeric: tabular-nums; color: #aeb9c8; margin-top: -7px; }
.range-mode, .mark-actions, .selected-summary { display: flex; align-items: center; gap: 8px; flex-wrap: wrap; }
.range-mode button { flex: 1; }
.range-mode .range-active { color: #b0e6d1; border-color: #508b76; background: #253b34; }
.range-controls { display: grid; gap: 10px; }
.selection-list { display: grid; gap: 6px; }
.selected-summary { justify-content: space-between; font-size: 13px; }
.range-row { display: flex; align-items: center; gap: 8px; flex-wrap: wrap; padding: 6px 8px; border: 1px solid #303b48; border-radius: 5px; font-size: 12px; font-variant-numeric: tabular-nums; }
.range-index { background: #253b34; color: #a8e0c9; padding: 2px 6px; border-radius: 4px; }
.range-time { white-space: nowrap; }
.range-length { margin-left: auto; }
.range-remove { padding: 2px 8px; font-size: 17px; line-height: 1.3; }
</style>
