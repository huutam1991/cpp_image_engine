<script setup>
import { computed, onUnmounted, ref, watch } from 'vue'
import { api } from '../api.js'
import { useFrameRange, validGeneration, generationPayload } from '../generationSettings.js'
import CommonGenerationSettings from './CommonGenerationSettings.vue'
import { frameNumber, listFrameManifest } from '../frameSequence.js'
import { activeState } from '../workflow.js'
import JobMonitor from './JobMonitor.vue'
import FrameSequencePlayer from './FrameSequencePlayer.vue'

const props = defineProps({
    workspace: { type: Object, required: true },
    connected: Boolean, submitting: Boolean, cancelling: Boolean,
    jobs: { type: Array, default: () => [] }, detail: Object,
})
const emit = defineEmits(['submit', 'select', 'cancel', 'inspect'])
const input = ref('')
const baseline = ref('')
const donor = ref('')
const output = ref('')
const { first, last, frameCount, pending: rangePending, error: rangeError, valid: rangeValid, payload: rangePayload, contains: rangeContains } = useFrameRange(input, 0)
const analysisEdge = ref(640)
const threshold = ref(0.10)
const flux = ref(0)
const prompt = ref('')
const manifest = ref([])
const frame = ref('')
const frameSize = ref(null)
const scan = ref(null)
const scanPage = ref(0)
const flaggedOnly = ref(true)
const scanLoading = ref(false)
const manifestLoading = ref(false)
const approvalLoading = ref(false)
const selected = ref([])
const pendingCarry = ref(null)
const carryMessage = ref('')
const drawing = ref(null)
const editor = ref(null)
const image = ref(null)
const previewProject = ref('')
const report = ref(null)
const reportFrame = ref('')
const playback = ref(false)
const revision = ref(0)
const error = ref('')
const previewError = ref('')
const selectedJobId = ref(null)
const pageSize = 50
const maxRegions = 128
let nextId = 0
let manifestController, scanController, approvalController, previewController
let scanEpoch = 0
let disposed = false
let pointerStart = null

const projects = computed(() => props.workspace.output_projects || [])
const localJobs = computed(() => props.jobs.filter(j => ['local_scan', 'local_repair'].includes(j.stage)))
const job = computed(() => localJobs.value.find(j => j.id === selectedJobId.value))
const scanJob = computed(() => localJobs.value.find(j => j.stage === 'local_scan' &&
    j.project === input.value && j.output === baseline.value))
const repairJob = computed(() => localJobs.value.find(j => j.stage === 'local_repair' &&
    j.project === input.value && j.baseline === baseline.value && j.output === output.value))
const busy = computed(() => localJobs.value.some(j => activeState(j.state)))
const locked = computed(() => busy.value || props.submitting || approvalLoading.value)
const ready = computed(() => props.connected && !locked.value && input.value && baseline.value)
const pages = computed(() => Math.max(1, Math.ceil((scan.value?.row_total || 0) / pageSize)))
const inspected = computed(() => scan.value?.rows?.find(r => r.name === frame.value))
const proposals = computed(() => inspected.value?.regions || [])
const frameRegions = computed(() => selected.value.filter(r => r.frame === frame.value))
const nextMatchedFrame = computed(() =>
{
    const index = manifest.value.findIndex(item => item.name === frame.value)
    return index >= 0 ? manifest.value[index + 1]?.name || '' : ''
})
const canNextFrame = computed(() => !locked.value && !manifestLoading.value && !pendingCarry.value && Boolean(nextMatchedFrame.value))
const validOutput = computed(() => /^[A-Za-z0-9_-][A-Za-z0-9_.-]{0,179}$/.test(output.value) && !projects.value.includes(output.value))
const validBox = r => [r.x, r.y, r.width, r.height].every(Number.isSafeInteger) &&
    r.x >= 0 && r.y >= 0 && r.width >= 4 && r.height >= 4 &&
    r.x + r.width <= r.frameWidth && r.y + r.height <= r.frameHeight &&
    r.width * r.height <= 0.8 * r.frameWidth * r.frameHeight
const validOptions = computed(() => Number.isInteger(analysisEdge.value) && analysisEdge.value >= 160 &&
    analysisEdge.value <= 1280 && Number.isFinite(threshold.value) && threshold.value >= 0.03 && threshold.value <= 0.5 &&
    rangeValid.value && validGeneration({ edge: false, flux: flux.value > 0 }))
const canRepair = computed(() => ready.value && !pendingCarry.value && validOutput.value && validOptions.value &&
    selected.value.length > 0 && selected.value.length <= maxRegions && selected.value.every(r => validBox(r) && rangeContains(frameNumber(r.frame))) &&
    (donor.value || flux.value > 0) && Number.isInteger(flux.value) && flux.value >= 0 && flux.value <= 50 &&
    donor.value !== baseline.value)
const reportMatches = computed(() => report.value?.complete && report.value?.input_project === input.value &&
    report.value?.baseline_project === baseline.value && report.value?.output_project === previewProject.value)
const px = x => x == null ? '—' : x.toFixed(2)
const percent = x => x == null ? '—' : (x * 100).toFixed(1) + '%'

function suggestOutput()
{
    if (!baseline.value) return ''
    const stem = baseline.value.slice(0, 160) + '_local'
    let result = stem
    for (let i = 2; projects.value.includes(result); i++) result = stem + '_' + i
    return result
}
watch(() => props.workspace, () =>
{
    if (!input.value) input.value = props.workspace.input_projects[0] || ''
    if (!baseline.value)
    {
        baseline.value = projects.value.filter(p => p.includes('_adaptive') && !p.includes('_local')).at(-1) || projects.value[0] || ''
    }
}, { immediate: true, deep: true })

function resetPointer()
{
    pointerStart = null
    drawing.value = null
}
watch(frame, () =>
{
    frameSize.value = null
    resetPointer()
    if (pendingCarry.value?.target !== frame.value)
    {
        pendingCarry.value = null
        carryMessage.value = ''
    }
})

async function loadManifest()
{
    manifestController?.abort()
    const controller = new AbortController()
    manifestController = controller
    manifest.value = []
    frame.value = ''
    if (!input.value || !baseline.value) return
    manifestLoading.value = true
    try
    {
        const [source, generated] = await Promise.all([
            listFrameManifest('input', input.value, controller.signal),
            listFrameManifest('output', baseline.value, controller.signal),
        ])
        if (controller.signal.aborted || disposed) return
        const sourceNames = new Set(source.map(r => r.name))
        manifest.value = generated.filter(r => sourceNames.has(r.name) && frameNumber(r.name) !== null)
            .sort((a, b) => frameNumber(a.name) - frameNumber(b.name))
        frame.value = manifest.value[0]?.name || ''
    }
    catch (err)
    {
        if (!controller.signal.aborted && !disposed) error.value = err.message
    }
    finally
    {
        if (!controller.signal.aborted && !disposed) manifestLoading.value = false
    }
}

async function loadScan(chooseFrame = false)
{
    scanController?.abort()
    const token = ++scanEpoch
    if (!input.value || !baseline.value || activeState(scanJob.value?.state)) return
    scanLoading.value = true
    const controller = new AbortController()
    scanController = controller
    try
    {
        const data = await api.localRegions(input.value, baseline.value, scanPage.value * pageSize,
            pageSize, flaggedOnly.value ? 'flagged' : 'all', controller.signal)
        if (disposed || token !== scanEpoch) return
        scan.value = data
        if (chooseFrame && data.rows[0]) frame.value = data.rows[0].name
    }
    catch (err)
    {
        if (disposed || token !== scanEpoch || controller.signal.aborted) return
        scan.value = null
        if (err.status !== 404) error.value = err.message
    }
    finally
    {
        if (!disposed && token === scanEpoch) scanLoading.value = false
    }
}

watch([input, baseline], () =>
{
    approvalController?.abort()
    pendingCarry.value = null
    carryMessage.value = ''
    selected.value = []
    scan.value = null
    scanPage.value = 0
    error.value = ''
    donor.value = projects.value.includes(input.value) && input.value !== baseline.value ? input.value : ''
    output.value = suggestOutput()
    previewProject.value = ''
    report.value = null
    playback.value = false
    loadManifest()
    loadScan()
}, { immediate: true })
watch(flaggedOnly, () =>
{
    scanPage.value = 0
    loadScan()
})
watch(scanPage, () => loadScan())
function selectJob(id)
{
    selectedJobId.value = id
    emit('select', id)
}
watch(() => localJobs.value[0]?.id, id =>
{
    if (id != null) selectJob(id)
}, { immediate: true })
watch(() => scanJob.value?.state, (state, previous) =>
{
    if (state === 'completed' && state !== previous)
    {
        scanPage.value = 0
        loadScan(true)
    }
})
watch(() => repairJob.value?.state, (state, previous) =>
{
    if (state === 'completed' && state !== previous)
    {
        previewProject.value = repairJob.value.output
        loadPreview()
    }
})

function runScan()
{
    if (!ready.value || !validOptions.value) return
    error.value = ''
    scan.value = null
    scanController?.abort()
    pendingCarry.value = null
    carryMessage.value = ''
    selected.value = []
    scanPage.value = 0
    emit('submit', { stage: 'local_scan', project: input.value, output: baseline.value,
        max_frames: 0, ...rangePayload(), ...generationPayload({ edge: false, flux: false }), analysis_edge: analysisEdge.value, region_threshold: threshold.value })
}

function keyOf(name, r)
{
    return [name, r.x, r.y, r.width, r.height].join(':')
}
function approved(name, r)
{
    return selected.value.some(item => keyOf(item.frame, item) === keyOf(name, r))
}
function addRegion(name, r, size)
{
    const region = { frame: name, x: r.x, y: r.y, width: r.width, height: r.height,
        frameWidth: size.width, frameHeight: size.height }
    if (!validBox(region))
    {
        error.value = 'Select a region of at least 4×4 pixels and at most 80% of the image.'
        return
    }
    if (selected.value.length >= maxRegions)
    {
        error.value = 'Review at most 128 regions per repair job.'
        return
    }
    if (!approved(name, r)) selected.value.push({ ...region, id: ++nextId })
}
function toggleProposal(row, r)
{
    if (locked.value) return
    const key = keyOf(row.name, r)
    const found = selected.value.findIndex(item => keyOf(item.frame, item) === key)
    if (found >= 0) selected.value.splice(found, 1)
    else addRegion(row.name, r, { width: row.width, height: row.height })
}
async function approveAll()
{
    if (!scan.value?.complete || !ready.value) return
    if (scan.value.regions > maxRegions)
    {
        error.value = 'More than 128 suggestions. Select a smaller batch or individual regions.'
        return
    }
    approvalLoading.value = true
    approvalController?.abort()
    const controller = new AbortController()
    approvalController = controller
    try
    {
        const rows = []
        for (let offset = 0;; offset += 200)
        {
            const page = await api.localRegions(input.value, baseline.value, offset, 200, 'flagged', controller.signal)
            if (controller.signal.aborted || disposed) return
            rows.push(...page.rows)
            if (offset + page.rows.length >= page.row_total || !page.rows.length) break
        }
        const count = rows.reduce((n, row) => n + row.regions.filter(r => !approved(row.name, r)).length, 0)
        if (count + selected.value.length > maxRegions) throw new Error('Too many approved regions; select a smaller batch.')
        for (const row of rows)
        {
            for (const region of row.regions) addRegion(row.name, region, { width: row.width, height: row.height })
        }
    }
    catch (err)
    {
        if (!controller.signal.aborted && !disposed) error.value = err.message
    }
    finally
    {
        if (!disposed && approvalController === controller) approvalLoading.value = false
    }
}
function removeRegion(id)
{
    if (locked.value) return
    selected.value = selected.value.filter(r => r.id !== id)
}

function clearApprovals()
{
    selected.value = []
    pendingCarry.value = null
    carryMessage.value = ''
}

function nextFrame()
{
    if (!canNextFrame.value) return
    const source = frame.value
    const target = nextMatchedFrame.value
    const adjacent = frameNumber(target) === frameNumber(source) + 1
    // Only carry explicitly selected regions, never all automatic scan suggestions.
    const regions = adjacent ? frameRegions.value.filter(validBox).map(r => ({ ...r })) : []
    pendingCarry.value = { target, regions, adjacent }
    carryMessage.value = ''
    frame.value = target
}

function imageLoaded(event)
{
    if (event.target !== image.value) return
    frameSize.value = { width: event.target.naturalWidth, height: event.target.naturalHeight }
    const carry = pendingCarry.value
    if (!carry || carry.target !== frame.value) return
    pendingCarry.value = null
    if (!carry.adjacent)
    {
        carryMessage.value = 'Skipped missing frames. No regions carried across the gap.'
        return
    }
    const size = frameSize.value
    let added = 0
    let skipped = 0
    for (const r of carry.regions)
    {
        // Preserve the same rectangle, scaling its edges if the frame size changed.
        const left = Math.round(r.x * size.width / r.frameWidth)
        const top = Math.round(r.y * size.height / r.frameHeight)
        const right = Math.round((r.x + r.width) * size.width / r.frameWidth)
        const bottom = Math.round((r.y + r.height) * size.height / r.frameHeight)
        const box = { x: left, y: top, width: right - left, height: bottom - top }
        if (approved(frame.value, box)) continue
        if (selected.value.length >= maxRegions || !validBox({ ...box, frameWidth: size.width, frameHeight: size.height }))
        {
            skipped++
            continue
        }
        addRegion(frame.value, box, size)
        added++
    }
    carryMessage.value = added ? 'Carried ' + added + ' region(s) from the previous frame. Remove unwanted regions with ×.' :
        'No new regions carried.'
    if (skipped) carryMessage.value += ' Skipped ' + skipped + ' region(s) due to size or the 128-region job limit.'
}

function imageFailed(event)
{
    if (event.target !== image.value) return
    if (pendingCarry.value?.target === frame.value)
    {
        pendingCarry.value = null
        carryMessage.value = 'Could not load the next frame. No regions carried.'
    }
}
function point(event)
{
    if (!image.value || !frameSize.value) return null
    const bounds = image.value.getBoundingClientRect()
    return {
        x: Math.round(Math.min(1, Math.max(0, (event.clientX - bounds.left) / bounds.width)) * frameSize.value.width),
        y: Math.round(Math.min(1, Math.max(0, (event.clientY - bounds.top) / bounds.height)) * frameSize.value.height),
    }
}
function beginDraw(event)
{
    if (locked.value || event.button !== 0 || !frameSize.value) return
    const start = point(event)
    if (!start) return
    pointerStart = start
    editor.value.setPointerCapture(event.pointerId)
    drawing.value = { x: start.x, y: start.y, width: 0, height: 0 }
}
function moveDraw(event)
{
    if (!pointerStart) return
    const end = point(event)
    if (!end) return
    drawing.value = { x: Math.min(pointerStart.x, end.x), y: Math.min(pointerStart.y, end.y),
        width: Math.abs(pointerStart.x - end.x), height: Math.abs(pointerStart.y - end.y) }
}
function endDraw(event)
{
    if (!pointerStart) return
    moveDraw(event)
    const region = drawing.value
    resetPointer()
    if (editor.value?.hasPointerCapture(event.pointerId)) editor.value.releasePointerCapture(event.pointerId)
    if (region?.width >= 4 && region.height >= 4 && frameSize.value) addRegion(frame.value, region, frameSize.value)
}
function boxStyle(r)
{
    const size = frameSize.value
    if (!size) return { display: 'none' }
    return { left: r.x / size.width * 100 + '%', top: r.y / size.height * 100 + '%',
        width: r.width / size.width * 100 + '%', height: r.height / size.height * 100 + '%' }
}

function runRepair()
{
    if (!canRepair.value) return
    if (!window.confirm('Create a preview using ' + selected.value.length + ' approved regions across ' +
        new Set(selected.value.map(r => r.frame)).size + ' frames? Up to ' + flux.value + ' new FLUX calls. Baseline stays unchanged.')) return
    error.value = ''
    report.value = null
    playback.value = false
    previewProject.value = output.value
    emit('submit', { stage: 'local_repair', project: input.value, baseline: baseline.value,
        donor: donor.value, output: output.value, analysis_edge: analysisEdge.value, max_flux_calls: flux.value,
        ...rangePayload(), ...generationPayload({ edge: false, flux: flux.value > 0 }),
        prompt: prompt.value, regions: selected.value.map(({ frame, x, y, width, height }) => ({ frame, x, y, width, height })) })
}

async function loadPreview()
{
    previewController?.abort()
    const controller = new AbortController()
    previewController = controller
    report.value = null
    playback.value = false
    previewError.value = ''
    if (!previewProject.value) return
    try
    {
        const data = await api.localCorrection(previewProject.value, controller.signal)
        if (controller.signal.aborted || disposed) return
        report.value = data
        reportFrame.value = data.rows[0]?.name || ''
        revision.value++
    }
    catch (err)
    {
        if (!controller.signal.aborted && !disposed)
        {
            previewError.value = err.status === 404 ? 'No completed local correction report for this project.' : err.message
        }
    }
}
function play(name = '')
{
    reportFrame.value = name || reportFrame.value
    revision.value++
    playback.value = true
}
onUnmounted(() =>
{
    disposed = true
    manifestController?.abort()
    scanController?.abort()
    approvalController?.abort()
    previewController?.abort()
})
</script>

<template>
    <div class="consistency-layout local-region-layout">
        <div class="consistency-top">
            <section class="panel">
                <div class="panel-heading"><div><h2>Scan for local distortion</h2><p>CPU optical flow and excess appearance change. Suggestions need visual review.</p></div><code class="module-name">Local region / CPU</code></div>
                <form class="stage-form" @submit.prevent="runScan">
                    <div class="form-row">
                        <label>Original project<select v-model="input" :disabled="locked"><option value="" disabled>Select original</option><option v-for="p in workspace.input_projects" :key="p">{{ p }}</option></select></label>
                        <label>Adaptive / generated baseline<select v-model="baseline" :disabled="locked"><option value="" disabled>Select baseline</option><option v-for="p in projects" :key="p">{{ p }}</option></select></label>
                    </div>
                    <div class="form-row">
                        <label>Analysis edge<input v-model.number="analysisEdge" :disabled="locked" type="number" min="160" max="1280" required></label>
                        <label>Risk threshold<input v-model.number="threshold" :disabled="locked" type="number" min="0.03" max="0.5" step="0.01" required></label>
                    </div>
                    <p class="small muted">Lower threshold = more suggestions. Scene cuts and gaps are not compared. The scan never modifies frames or calls FLUX.</p>
                    <CommonGenerationSettings v-model:first-frame="first" v-model:last-frame="last"
                        :frame-count="frameCount" :pending="rangePending" :error="rangeError" :disabled="locked"
                        fixed-resolution :no-flux="flux === 0" repair
                        scope-note="Applies to scan and repair. All approved regions must be within the range; other baseline frames remain unchanged." />
                    <div class="form-actions"><button class="secondary" type="button" :disabled="!ready || scanLoading" @click="loadScan(true)">Load scan report</button><button class="primary" :disabled="!ready || !validOptions" type="submit">Scan regions</button></div>
                </form>
            </section>
            <JobMonitor :jobs="localJobs" :selected-id="job?.id" :detail="detail" :connected="connected" :cancelling="cancelling" @select="selectJob" @cancel="emit('cancel', $event)" />
        </div>

        <div v-if="error" class="message error-box" role="alert"><span>{{ error }}</span><button class="text-button" @click="error = ''">×</button></div>
        <section class="panel">
            <div class="panel-heading"><div><h2>Review &amp; approve regions</h2><p>Red rectangles are suggestions. Green rectangles are approved. Drag to select a region. Next frame carries approved rectangles forward; × removes a rectangle from the current frame.</p></div><span class="small muted">{{ selected.length }} approved / {{ maxRegions }}</span></div>
            <div class="analysis-results local-review">
                <div v-if="scan?.complete" class="analysis-metrics">
                    <div><span>Scanned frames</span><strong>{{ scan.total_frames }}</strong></div>
                    <div><span>Flagged frames</span><strong>{{ scan.flagged_frames }}</strong></div>
                    <div><span>Suspect regions</span><strong>{{ scan.regions }}</strong></div>
                    <div><span>Approved regions</span><strong>{{ selected.length }}</strong></div>
                </div>
                <div class="local-toolbar">
                    <label>Frame<select v-model="frame" :disabled="locked || manifestLoading || !manifest.length"><option v-if="!manifest.length" value="">No matched frames</option><option v-for="item in manifest" :key="item.name" :value="item.name">{{ item.name }}</option></select></label>
                    <button class="secondary small-button" :disabled="!canNextFrame" @click="nextFrame">Next frame →</button>
                    <button class="secondary small-button" :disabled="!scan?.regions || locked" @click="approveAll">Approve all suggestions</button>
                    <button class="secondary small-button" :disabled="!selected.length || locked" @click="clearApprovals">Clear approvals</button>
                </div>
                <p v-if="pendingCarry || carryMessage" class="small muted local-carry-status" role="status">{{ pendingCarry ? 'Loading next frame…' : carryMessage }}</p>
                <div v-if="frame" class="comparison local-comparison">
                    <figure><figcaption>Original video</figcaption><img class="local-image" :src="api.frame('input', input, frame)" alt="Original frame"></figure>
                    <figure><figcaption>Baseline — draw to approve a region</figcaption>
                        <div ref="editor" class="local-region-editor" aria-label="Draw a repair rectangle" @pointerdown.prevent="beginDraw" @pointermove="moveDraw" @pointerup="endDraw" @pointercancel="resetPointer" @lostpointercapture="resetPointer">
                            <img :key="baseline + '/' + frame" ref="image" class="local-image" :src="api.frame('output', baseline, frame)" alt="Baseline frame" draggable="false" @load="imageLoaded" @error="imageFailed">
                            <template v-if="frameSize">
                                <div v-for="(r, index) in proposals" :key="'suggestion-' + index" class="local-box" :class="{ approved: approved(frame, r) }" :style="boxStyle(r)"><span>{{ index + 1 }}</span></div>
                                <div v-for="(r, index) in frameRegions" :key="r.id" class="local-box approved" :style="boxStyle(r)">
                                    <button type="button" class="local-remove-region" :disabled="locked" :aria-label="'Remove approved region ' + (index + 1) + ' from ' + frame" title="Remove region" @pointerdown.stop @pointerup.stop @click.stop="removeRegion(r.id)">×</button>
                                </div>
                                <div v-if="drawing" class="local-box drawing" :style="boxStyle(drawing)"></div>
                            </template>
                        </div>
                    </figure>
                    <figure v-if="donor"><figcaption>Same-frame donor · {{ donor }}</figcaption><img :key="donor + '/' + frame" class="local-image" :src="api.frame('output', donor, frame)" alt="Donor frame (missing frames require explicit FLUX budget)"></figure>
                </div>
                <div v-if="inspected" class="local-proposals">
                    <div class="local-toolbar"><strong>{{ proposals.length }} suggestions for {{ frame }}</strong><span v-if="!inspected.neighbours" class="small muted">No comparable neighbour. Manual review only.</span></div>
                    <button v-for="(r, i) in proposals" :key="i" class="secondary small-button" :class="{ 'local-approved-button': approved(frame, r) }" :disabled="locked" @click="toggleProposal(inspected, r)">{{ approved(frame, r) ? '✓ Approved' : 'Approve' }} region {{ i + 1 }} · Risk {{ percent(r.risk) }}</button>
                </div>
                <div v-if="scan?.complete" class="local-scan-list">
                    <div class="local-toolbar"><h3>Scan results</h3><label class="local-inline"><input v-model="flaggedOnly" type="checkbox"> Flagged only</label><span class="small muted">{{ scan.row_total }} frames</span></div>
                    <div class="analysis-table-wrap">
                        <table class="scene-table analysis-table"><thead><tr><th>Frame</th><th>Regions</th><th>Neighbours</th><th></th></tr></thead>
                            <tbody><tr v-for="row in scan.rows" :key="row.name" :class="{ 'analysis-selected': frame === row.name }">
                                <td><button class="text-button" :disabled="locked" @click="frame = row.name">{{ row.name }}</button></td><td>{{ row.regions.length }}</td><td>{{ row.neighbours }}</td>
                                <td><button class="secondary small-button" :disabled="locked || !row.regions.length" @click="row.regions.forEach(r => { if (!approved(row.name, r)) addRegion(row.name, r, { width: row.width, height: row.height }) })">Approve frame regions</button></td>
                            </tr></tbody>
                        </table>
                        <div v-if="!scan.rows.length" class="empty-state compact">No suggestions on this page. You can still draw a manual region.</div>
                    </div>
                    <div class="pagination"><button class="secondary small-button" :disabled="scanPage === 0 || scanLoading" @click="scanPage--">Previous</button><span class="small muted">Page {{ scanPage + 1 }} / {{ pages }}</span><button class="secondary small-button" :disabled="scanPage + 1 >= pages || scanLoading" @click="scanPage++">Next</button></div>
                </div>
            </div>
        </section>
        <section class="panel">
            <div class="panel-heading"><div><h2>Repair approved regions</h2><p>A new preview project is created. The baseline and all pixels outside approved rectangles are preserved.</p></div></div>
            <div class="stage-form">
                <div v-if="selected.length" class="analysis-table-wrap local-approval-table">
                    <table class="scene-table analysis-table"><thead><tr><th>Frame</th><th>X</th><th>Y</th><th>Width</th><th>Height</th><th></th></tr></thead><tbody>
                        <tr v-for="(r, index) in selected" :key="r.id">
                            <td><button class="text-button" :disabled="locked" @click="frame = r.frame">{{ r.frame }}</button></td>
                            <td v-for="k in ['x','y','width','height']" :key="k"><input v-model.number="r[k]" :aria-label="k + ' region ' + (index + 1)" :disabled="locked" type="number" min="0" :max="k === 'x' || k === 'width' ? r.frameWidth : r.frameHeight" :class="{ invalid: !validBox(r) }"></td>
                            <td><button class="text-button" :disabled="locked" @click="removeRegion(r.id)">Remove</button></td>
                        </tr>
                    </tbody></table>
                </div>
                <p v-else class="small muted">No regions approved. Select scan suggestions or draw on the baseline.</p>
                <div class="form-row">
                    <label>Reuse donor FLUX project<select v-model="donor" :disabled="locked"><option value="">Generate new donor (requires FLUX budget)</option><option v-for="p in projects.filter(p => p !== baseline)" :key="p">{{ p }}</option></select></label>
                    <label>New preview project<input v-model.trim="output" :disabled="locked" maxlength="180" placeholder="video_1_adaptive_local"></label>
                </div>
                <div class="form-row">
                    <label>Max new FLUX calls (0 = reuse only)<input v-model.number="flux" :disabled="locked" type="number" min="0" max="50"></label>
                </div>
                <label v-if="flux > 0">Optional prompt override<input v-model="prompt" :disabled="locked" maxlength="16000" placeholder="Use baseline generation prompt"></label>
                <p class="small muted">A donor must have the same resolution. If a donor frame is missing, an explicitly budgeted FLUX call renders a full donor internally, then only the approved pixels are composited. Local alignment and a narrow inside-edge feather reduce seams.</p>
                <p v-if="selected.some(r => !rangeContains(frameNumber(r.frame)))" class="field-note warning">Approved regions outside the common frame range. Expand the range or remove those regions.</p>
                <div class="form-actions"><span class="small muted">{{ new Set(selected.map(r => r.frame)).size }} frames · {{ selected.length }} regions</span><button class="primary" :disabled="!canRepair" @click="runRepair">Fix selected regions</button></div>
            </div>
        </section>
        <section class="panel">
            <div class="panel-heading"><div><h2>Correction preview &amp; validation</h2><p>Compare local motion residuals with neighbours. Review warnings and playback before using the preview.</p></div></div>
            <div class="analysis-results">
                <div class="local-toolbar"><label>Preview project<select v-model="previewProject" @change="loadPreview"><option value="">Choose preview</option><option v-for="p in projects" :key="p">{{ p }}</option><option v-if="previewProject && !projects.includes(previewProject)" :value="previewProject">{{ previewProject }}</option></select></label><button class="secondary small-button" :disabled="!previewProject" @click="loadPreview">Load preview report</button></div>
                <p v-if="previewError" class="small muted">{{ previewError }}</p>
                <div v-if="reportMatches">
                    <div class="analysis-metrics">
                        <div><span>Patched frames</span><strong>{{ report.patched_frames }}</strong></div><div><span>New FLUX calls</span><strong>{{ report.flux_calls }}</strong></div><div><span>Review</span><strong>{{ report.review }}</strong></div><div><span>Uncertain</span><strong>{{ report.uncertain }}</strong></div>
                    </div>
                    <div class="local-toolbar"><span class="small muted">Residual: lower is better. Pass is a temporal heuristic, not anatomy accuracy.</span><button class="secondary small-button" @click="emit('inspect', { input, output: previewProject })">Full consistency check</button><button class="primary small-button" @click="play()">Before / After Playback</button></div>
                    <div class="analysis-table-wrap">
                        <table class="scene-table analysis-table"><thead><tr><th>Frame</th><th>Region</th><th>Donor</th><th>Before</th><th>After</th><th>Support</th><th>Motion error (px)</th><th>Status</th></tr></thead><tbody>
                            <tr v-for="(row, i) in report.rows" :key="i" :class="{ 'analysis-selected': reportFrame === row.name }">
                                <td><button class="text-button" @click="reportFrame = row.name; playback = false">{{ row.name }}</button></td><td>{{ row.x }}, {{ row.y }} · {{ row.width }}×{{ row.height }}</td><td>{{ row.method }}</td><td>{{ percent(row.before) }}</td><td>{{ percent(row.after) }}</td><td>{{ percent(row.support) }}</td><td>{{ px(row.motion_before_px) }} → {{ px(row.motion_after_px) }}</td><td><span class="status" :class="'quality-' + row.status">{{ row.status }}</span></td>
                            </tr>
                        </tbody></table>
                    </div>
                    <div v-if="reportFrame" class="comparison local-comparison local-result">
                        <figure><figcaption>Before · {{ reportFrame }}</figcaption><img class="local-image" :src="api.frame('output', baseline, reportFrame)" alt="Before local repair"></figure>
                        <figure><figcaption>After · preview</figcaption><img class="local-image" :src="api.frame('output', previewProject, reportFrame)" alt="After local repair"></figure>
                    </div>
                    <p class="small muted">The preview contains the approved patches, including any marked review or uncertain. Do not use flagged results without visual verification; rerun a subset or adjust the rectangle if needed.</p>
                </div>
                <p v-else-if="report" class="small muted">This preview belongs to another source or baseline project.</p>
            </div>
        </section>
        <section v-if="playback && reportMatches" class="panel">
            <div class="panel-heading"><h2>Before / After Playback</h2><button class="secondary small-button" @click="playback = false">Close player</button></div>
            <FrameSequencePlayer :source-project="report?.input_project || input" :input-project="baseline" :output-project="previewProject" :initial-frame="reportFrame" :revision="revision" input-kind="output" first-label="Before" second-label="After" />
        </section>
    </div>
</template>

<style scoped>
.form-actions { display: flex; align-items: center; justify-content: space-between; gap: 12px; flex-wrap: wrap; }
.local-three { grid-template-columns: repeat(3, minmax(0, 1fr)); }
.local-toolbar { display: flex; gap: 10px; align-items: end; flex-wrap: wrap; margin: 14px 0; }
.local-toolbar label { flex: 1; min-width: 200px; }
.local-toolbar .local-inline { flex: none; min-width: 0; display: flex; flex-direction: row; align-items: center; gap: 6px; white-space: nowrap; }
.local-toolbar .local-inline input { width: auto; }
.local-comparison { padding: 0; align-items: start; }
.local-image { display: block; width: 100%; height: auto; border-radius: 5px; background: #0f141c; }
.local-region-editor { position: relative; overflow: hidden; cursor: crosshair; touch-action: none; user-select: none; }
.local-region-editor img { pointer-events: none; }
.local-box { position: absolute; border: 2px solid #ff5f66; border-radius: 4px; box-shadow: 0 0 0 1px #10141b88; background: #ff505018; pointer-events: none; }
.local-box span { position: absolute; top: 0; left: 0; background: #a9222b; color: white; padding: 1px 4px; font-size: 11px; }
.local-box.approved, .local-box.drawing { border-color: #86e2b1; background: #68d3a222; }
.local-box.approved span { background: #256449; }
.local-box.drawing { border-style: dashed; }
.local-remove-region { position: absolute; z-index: 2; right: -2px; top: -2px; pointer-events: auto; display: grid; place-items: center; width: 24px; height: 24px; min-width: 24px; padding: 0; border: 1px solid #86e2b1; border-radius: 4px; background: #256449; color: white; font-size: 20px; line-height: 1; cursor: pointer; }
.local-remove-region:hover:not(:disabled) { background: #a9222b; border-color: #ff5f66; }
.local-carry-status { margin: -4px 0 12px; }
.local-proposals { margin: 12px 0; }
.local-proposals button { margin: 0 6px 6px 0; }
.local-approved-button { color: #9be7bf; border-color: #527b63; }
.local-approval-table input { padding: 6px; min-width: 55px; max-width: 90px; }
.local-approval-table input.invalid { border-color: #ff5f66; }
.local-result { margin: 16px 0; }
.local-review { padding-bottom: 18px; }
@media (max-width: 850px) { .local-three { grid-template-columns: 1fr; } }
</style>
