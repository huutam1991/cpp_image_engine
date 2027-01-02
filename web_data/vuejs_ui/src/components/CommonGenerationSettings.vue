<script setup>
import { computed } from 'vue'
import { generationSettings, rangeValid } from '../generationSettings.js'
import { MAX_SAMPLING_STEPS } from '../workflow.js'

const first = defineModel('firstFrame', { type: [Number, String], required: true })
const last = defineModel('lastFrame', { type: [Number, String], required: true })
const props = defineProps({
    frameCount: Number,
    pending: Boolean,
    error: String,
    disabled: Boolean,
    limit: { type: Number, default: 50000 },
    fixedResolution: Boolean,
    noFlux: Boolean,
    anchorMode: Boolean,
    repair: Boolean,
    scopeNote: String,
})
const valid = computed(() => rangeValid(first.value, last.value, props.frameCount, props.limit))
function allFrames()
{
    first.value = 0
    last.value = Math.min(props.frameCount, props.limit) - 1
}
</script>

<template>
    <fieldset class="common-generation">
        <legend>Common generation settings</legend>
        <div class="common-grid">
            <label>First frame
                <input v-model.number="first" :disabled="disabled || pending" required type="number" min="0"
                    :max="frameCount > 0 ? frameCount - 1 : undefined" step="1" />
            </label>
            <label>Last frame (inclusive)
                <input v-model.number="last" :disabled="disabled || pending" required type="number" :min="first || 0"
                    :max="frameCount > 0 ? frameCount - 1 : undefined" step="1" />
            </label>
        </div>
        <div class="common-range-note">
            <span class="small muted" role="status">
                <template v-if="pending">Loading source frames…</template>
                <template v-else-if="frameCount > 0">
                    Available: 0–{{ frameCount - 1 }}<template v-if="valid"> · {{ last - first + 1 }} selected</template><template v-else> · Invalid range (max {{ limit.toLocaleString() }} frames)</template>
                </template>
                <template v-else>{{ error || 'No source frames available.' }}</template>
            </span>
            <button type="button" class="text-button" :disabled="disabled || pending || !frameCount" @click="allFrames">
                {{ frameCount > limit ? 'First ' + limit.toLocaleString() : 'All frames' }}
            </button>
        </div>
        <p v-if="scopeNote" class="small muted">{{ scopeNote }}</p>
        <div class="common-grid">
            <label>Long edge (pixels)
                <input v-if="fixedResolution" value="Match baseline" disabled />
                <input v-else v-model.number="generationSettings.longEdge" :disabled="disabled" required type="number" min="128" max="2048" step="32" />
            </label>
            <label>Sampling steps
                <input v-if="noFlux" value="No FLUX calls" disabled />
                <input v-else v-model.number="generationSettings.samplingSteps" :disabled="disabled" required type="number" min="1" :max="MAX_SAMPLING_STEPS" step="1" />
            </label>
        </div>
        <p class="small muted">
            <template v-if="fixedResolution">Output retains baseline dimensions.</template>
            <template v-else-if="anchorMode">New anchors use this resolution; a reused first anchor sets the output size.</template>
            <template v-else>1024 for testing, 1920 for HD. Model alignment may adjust the dimensions.</template>
            <template v-if="!noFlux && repair"> Sampling applies only to new FLUX calls.</template>
        </p>
        <div class="common-cooling-header">
            <strong>Cooling breaks</strong>
            <span class="common-shared">Shared across features</span>
        </div>
        <div class="common-grid">
            <label>Rest every (frames)
                <input v-model.number="generationSettings.cooldownFrames" :disabled="disabled" type="number" required min="0" max="1000000" step="1" />
            </label>
            <label>Rest duration (minutes)
                <input v-model.number="generationSettings.cooldownMinutes" :disabled="disabled || generationSettings.cooldownFrames === 0" required type="number" min="1" max="1440" step="1" />
            </label>
        </div>
        <p class="small muted" role="status">
            <template v-if="generationSettings.cooldownFrames === 0">0 = no scheduled breaks.</template>
            <template v-else>Automatically pause after every {{ generationSettings.cooldownFrames }} completed work frames for {{ generationSettings.cooldownMinutes }} min, then resume. No temperature monitoring.</template>
        </p>
    </fieldset>
</template>

<style scoped>
.common-generation { min-width:0; margin:0; padding:15px; border:1px solid #487b89; border-left:3px solid #77d3e1; border-radius:9px; background:rgba(46,115,134,.09); display:flex; flex-direction:column; gap:13px; }
.common-generation legend { padding:0 8px; font-size:13px; font-weight:700; color:#a5e4ed; }
.common-grid { display:grid; grid-template-columns:repeat(2,minmax(0,1fr)); gap:12px; }
.common-grid label { display:grid; gap:7px; min-width:0; font-size:12px; }
.common-range-note,.common-cooling-header { display:flex; align-items:center; justify-content:space-between; gap:10px; flex-wrap:wrap; }
.common-cooling-header { border-top:1px solid rgba(119,211,225,.20); padding-top:12px; font-size:12px; }
.common-shared { color:#a5e4ed; font-size:11px; }
.common-generation p { margin:0; line-height:1.5; }
@media(max-width:550px) { .common-grid { grid-template-columns:1fr; } }
</style>
