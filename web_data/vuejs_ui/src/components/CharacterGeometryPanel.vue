<script setup>
import { computed, onMounted, onUnmounted, ref, watch } from 'vue'
import { api } from '../api.js'
import { useFrameRange, validGeneration, generationPayload } from '../generationSettings.js'
import CommonGenerationSettings from './CommonGenerationSettings.vue'
import CooldownStatus from './CooldownStatus.vue'
import { activeState, progress } from '../workflow.js'
import FrameSequencePlayer from './FrameSequencePlayer.vue'

const props = defineProps({
    workspace: { type: Object, required: true }, connected: Boolean, submitting: Boolean,
    cancelling: Boolean, jobs: { type: Array, default: () => [] }, detail: Object,
})
const emit = defineEmits(['submit', 'select', 'cancel', 'inspect'])
const input = ref('')
const baseline = ref('')
const output = ref('')
const { first, last, frameCount, pending: rangePending, error: rangeError, valid: rangeValid, payload: rangePayload } = useFrameRange(input)
const edge = ref(640)
const confidence = ref(65)
const minChange = ref(4)
const maxChange = ref(15)
const window = ref(4)
const silhouette = ref(true)
const report = ref(null)
const frame = ref('')
const page = ref(0)
const playback = ref(false)
const error = ref('')
const revision = ref(0)
const compare = ref(null)
const compareError = ref('')
const comparing = ref(false)
let compareToken = 0
let timer, controller
let disposed = false, token = 0

const projects = computed(() => props.workspace.output_projects || [])
const job = computed(() => props.jobs.find(j => j.stage === 'geometry' && j.output === output.value))
const busy = computed(() => Boolean(job.value && activeState(job.value.state)))
const exists = computed(() => projects.value.includes(output.value))
const validName = computed(() => /^[A-Za-z0-9_-][A-Za-z0-9_.-]{0,179}$/.test(output.value))
const integer = (n, a, b) => Number.isInteger(n) && n >= a && n <= b
const canRun = computed(() => props.connected && !props.submitting && !busy.value && input.value &&
    baseline.value && validName.value && !exists.value && baseline.value !== output.value &&
    rangeValid.value && validGeneration({ edge: false, flux: false }) && integer(edge.value, 320, 768) &&
    integer(confidence.value, 45, 95) && Number.isFinite(minChange.value) && minChange.value >= 1.5 && minChange.value <= 20 &&
    integer(maxChange.value, 3, 25) && integer(window.value, 2, 12))
const percentage = computed(() => job.value ? progress(job.value) : report.value?.complete ? 100 : 0)
const pages = computed(() => Math.max(1, Math.ceil((report.value?.row_total || 0) / 25)))
const selected = computed(() => report.value?.rows?.find(r => r.name === frame.value) || report.value?.rows?.[0])
const log = computed(() => props.detail?.id === job.value?.id ? props.detail?.log : '')
const pct = value => Number.isFinite(value) ? (value * 100).toFixed(1) + '%' : '—'
const num = value => Number.isFinite(value) ? value.toFixed(3) : '—'
const statusName = value => ({ corrected_review: 'Corrected · review', corrected: 'Corrected', unchanged: 'Unchanged', stable: 'Stable', review: 'Review' }[value] || value)
function suggest()
{
    const stem = (baseline.value || 'video').slice(0, 150) + '_geometry'
    let name = stem
    for (let i = 2; projects.value.includes(name); ++i) name = stem + '_' + i
    return name
}
function chooseBaseline()
{
    const list = projects.value.filter(p => p.startsWith(input.value + '_segmented')).sort((a,b) => a.localeCompare(b,undefined,{numeric:true}))
    baseline.value = list.at(-1) || projects.value.find(p => p.startsWith(input.value + '_adaptive')) || projects.value[0] || ''
}
watch(() => props.workspace.input_projects, list =>
{
    if (!list.includes(input.value)) input.value = list[0] || ''
}, { immediate: true })
watch(input, chooseBaseline, { immediate: true })
watch(projects, list =>
{
    if (!list.includes(baseline.value)) chooseBaseline()
}, { immediate: true })
watch(baseline, () => { output.value = suggest() }, { immediate: true })
async function load()
{
    controller?.abort()
    const current = ++token
    if (!validName.value) return
    controller = new AbortController()
    try
    {
        const data = await api.geometry(output.value, page.value * 25, 25, controller.signal)
        if (disposed || current !== token) return
        report.value = data
        error.value = ''
        if (page.value >= pages.value) page.value = pages.value - 1
    }
    catch (e)
    {
        if (disposed || current !== token || e.name === 'AbortError') return
        if (e.status === 404) report.value = null
        else error.value = e.message
    }
}
watch(output, () =>
{
    report.value = null
    frame.value = ''
    playback.value = false
    compare.value = null
    compareError.value = ''
    comparing.value = false
    ++compareToken
    page.value = 0
    load()
})
watch(page, load)
watch(() => job.value?.state, load)
function run()
{
    emit('submit', { stage: 'geometry', project: input.value, baseline: baseline.value, output: output.value,
        max_frames: 0, ...rangePayload(), ...generationPayload({ edge: false, flux: false }), analysis_edge: edge.value, geometry_confidence: confidence.value / 100,
        geometry_min_change: minChange.value / 100, geometry_max_scale_change: maxChange.value / 100,
        geometry_window: window.value, geometry_silhouette: silhouette.value })
}
function openPlayback()
{
    playback.value = true
    revision.value++
}
function boxStyle(r)
{
    const b = r.box, w = report.value.analysis_width, h = report.value.analysis_height
    if (!b || !w || !h) return {}
    return { left: (b.x/w*100)+'%', top: (b.y/h*100)+'%', width: (b.width/w*100)+'%', height: (b.height/h*100)+'%' }
}
async function compareScores()
{
    if (!report.value?.complete) return
    const current = ++compareToken
    const r = report.value
    comparing.value = true
    compare.value = null
    compareError.value = ''
    try
    {
        const [a,b] = await Promise.all([
            api.consistency(r.input_project,r.baseline_project,0,200,'all'),
            api.consistency(r.input_project,r.output_project,0,200,'all'),
        ])
        if (disposed || current !== compareToken) return
        const key = row => row.previous_frame + ':' + row.frame
        if (!a.complete || !b.complete || a.analysis_edge !== b.analysis_edge || a.threshold !== b.threshold ||
            a.total_pairs !== b.total_pairs || !a.total_pairs || a.total_pairs > 200 ||
            a.rows.length !== a.total_pairs || b.rows.length !== b.total_pairs ||
            a.rows.some((row,i)=>key(row)!==key(b.rows[i])) || !Number.isFinite(a.mean_score) || !Number.isFinite(b.mean_score))
        {
            compareError.value = 'Run consistency analysis with identical analysis edge, threshold and frame pairs on both projects (up to 200 pairs).'
            return
        }
        compare.value = { before:a.mean_score, after:b.mean_score, pairs:a.total_pairs }
    }
    catch (e)
    {
        if (!disposed && current === compareToken) compareError.value = e.message
    }
    finally
    {
        if (!disposed && current === compareToken) comparing.value = false
    }
}
onMounted(() => { load(); timer = setInterval(load,2000) })
onUnmounted(() => { disposed=true; clearInterval(timer); controller?.abort() })
</script>

<template>
    <div class="geometry">
        <div class="geometry-grid">
            <section class="panel">
                <div class="panel-heading"><div><h2>Geometry correction</h2><p>CPU pose tracking and source-relative scale correction.</p></div><span class="small muted">0 FLUX calls</span></div>
                <form class="geometry-body" @submit.prevent="run">
                    <div class="geometry-fields">
                        <label>Original project<select v-model="input" :disabled="busy"><option v-for="name in workspace.input_projects" :key="name">{{ name }}</option></select></label>
                        <label>Generated baseline<select v-model="baseline" :disabled="busy"><option v-for="name in projects" :key="name">{{ name }}</option></select></label>
                        <label class="wide">New output project<input v-model.trim="output" required :disabled="busy" /></label>
                        <CommonGenerationSettings class="wide" v-model:first-frame="first" v-model:last-frame="last"
                            :frame-count="frameCount" :pending="rangePending" :error="rangeError" :disabled="busy" fixed-resolution no-flux
                            scope-note="Only matching baseline frames in this range are processed; pose analysis and correction both count toward the cooling interval." />
                        <label>Analysis long edge<input v-model.number="edge" type="number" min="320" max="768" :disabled="busy" /></label>
                        <label>Person confidence (%)<input v-model.number="confidence" type="number" min="45" max="95" :disabled="busy" /></label>
                        <label>Minimum geometry drift (%)<input v-model.number="minChange" type="number" min="1.5" max="20" step="0.5" :disabled="busy" /></label>
                        <label>Max scale correction (%)<input v-model.number="maxChange" type="number" min="3" max="25" :disabled="busy" /></label>
                        <label>Reference window (frames each side)<input v-model.number="window" type="number" min="2" max="12" :disabled="busy" /></label>
                        <label class="wide inline-check"><input v-model="silhouette" type="checkbox" :disabled="busy" /> Allow silhouette correction only with verified background support</label>
                    </div>
                    <p class="small muted">Requires scenes.csv and pose weights from install_library.sh. Ambiguous matches and unsafe warps are copied unchanged. Interior corrections preserve the silhouette; contour changes require safe isolation and a clean nearby plate if background is revealed.</p>
                    <div class="geometry-actions"><button type="button" class="secondary" :disabled="busy" @click="output=suggest()">New output name</button><button class="primary" :disabled="!canRun">Run geometry stabilization</button></div>
                    <label class="small">Load existing geometry report<select :disabled="busy" :value="exists ? output : ''" @change="output = $event.target.value || suggest()"><option value="">Choose output</option><option v-for="name in projects" :key="name">{{ name }}</option></select></label>
                </form>
            </section>
            <section class="panel">
                <div class="panel-heading"><div><h2>Worker progress</h2><p>Pose analysis → safe correction → consistency check</p></div><span v-if="job" class="small muted">{{ job.state }}</span></div>
                <div class="geometry-body">
                    <div class="progress-heading"><strong>{{ report?.phase || job?.state || 'Ready' }}</strong><span>{{ report?.analyzed_frames ?? 0 }} analyzed · {{ report?.processed_frames ?? 0 }}/{{ report?.total_frames ?? 0 }} saved</span></div>
                    <div class="progress-track"><div :style="{ width: (percentage ?? 0) + '%' }"></div></div>
                    <CooldownStatus :job="job" />
                    <div v-if="job" class="geometry-actions"><button class="secondary" @click="emit('select',job.id)">View worker log</button><button v-if="busy" class="secondary" :disabled="cancelling" @click="emit('cancel',job.id)">Cancel</button></div>
                    <pre v-if="log" class="geometry-log">{{ log }}</pre>
                    <p v-if="error || report?.error" class="error-box">{{ error || report.error }}</p>
                </div>
            </section>
        </div>
        <section v-if="report" class="panel">
            <div class="panel-heading"><div><h2>{{ report.output_project }}</h2><p>{{ report.baseline_project }} → corrected preview · {{ report.analysis_width }} × {{ report.analysis_height }} analysis</p></div><button class="secondary small-button" @click="load">Refresh</button></div>
            <div class="geometry-body">
                <div class="geometry-metrics">
                    <div class="stat"><span>Corrected frames</span><strong>{{ report.corrected_frames }}</strong></div>
                    <div class="stat"><span>Frames needing review</span><strong>{{ report.review_frames }}</strong></div>
                    <div class="stat"><span>Source tracks</span><strong>{{ report.tracks }}</strong></div>
                    <div class="stat"><span>New FLUX calls</span><strong>{{ report.new_flux_calls }}</strong></div>
                    <div class="stat"><span>Silhouette corrections</span><strong>{{ report.silhouette_corrections }}</strong></div>
                    <div class="stat"><span>Interior corrections</span><strong>{{ report.interior_corrections }}</strong></div>
                    <div class="stat"><span>CPU pose calls</span><strong>{{ report.pose_calls }}</strong></div>
                    <div class="stat"><span>CPU mask calls</span><strong>{{ report.segmentation_calls }}</strong></div>
                </div>
                <p v-if="report.consistency" class="small">Temporal recheck: {{ report.consistency.mean_score?.toFixed(1) ?? '—' }}/100 · {{ report.consistency.pass }} pass · {{ report.consistency.review }} review · {{ report.consistency.uncertain }} uncertain. Heuristic, not visual accuracy.</p>
                <div class="geometry-actions">
                    <button class="secondary" :disabled="!report.complete || comparing" @click="compareScores">{{ comparing ? 'Comparing…' : 'Compare scores' }}</button>
                    <button class="secondary" :disabled="!report.complete" @click="emit('inspect',{ input: report.input_project, output: report.output_project })">View consistency</button>
                    <button class="primary" :disabled="!report.processed_frames" @click="openPlayback">Compare playback</button>
                </div>
                <p v-if="compareError" class="small muted">{{ compareError }}</p>
                <p v-if="compare" class="small">Same {{ compare.pairs }} pairs: {{ compare.before.toFixed(1) }} → {{ compare.after.toFixed(1) }}/100 ({{ (compare.after-compare.before).toFixed(1) }} score points)</p>
                <FrameSequencePlayer v-if="playback" :source-project="report.input_project" :input-project="report.baseline_project" :output-project="report.output_project" input-kind="output"
                    :first-label="report.baseline_project" second-label="Character geometry" :initial-frame="frame" :revision="revision" />
                <div class="analysis-table-wrap">
                    <table class="scene-table analysis-table">
                        <thead><tr><th>Frame</th><th>Scene</th><th>Matched / detected</th><th>Changed pixels</th><th>Temporal residual Δ</th><th>Status</th></tr></thead>
                        <tbody><tr v-for="row in report.rows" :key="row.name" :class="{'analysis-selected':selected?.name===row.name}" @click="frame=row.name">
                            <td>{{ row.frame }}</td><td>{{ row.scene }}</td><td>{{ row.matched }} / {{ row.persons }}</td><td>{{ pct(row.changed_fraction) }}</td><td>{{ num(row.temporal_delta) }}</td><td :class="row.status.includes('review') ? 'review' : 'good'">{{ statusName(row.status) }}</td>
                        </tr></tbody>
                    </table>
                </div>
                <div class="geometry-actions"><button class="secondary" :disabled="page===0" @click="page--">Previous</button><span class="small muted">{{ page+1 }} / {{ pages }}</span><button class="secondary" :disabled="page+1>=pages" @click="page++">Next</button></div>
                <template v-if="selected">
                    <h3>Frame {{ selected.frame }}</h3>
                    <div class="geometry-preview">
                        <figure><figcaption>Generated baseline · tracked people</figcaption><div class="pose-image"><img :src="api.frame('output',report.baseline_project,selected.name)" alt="Geometry baseline frame" /><div v-for="region in selected.regions" :key="region.track" class="pose-box" :class="{ rejected: region.status==='review' }" :style="boxStyle(region)"><span>{{ region.track }}</span></div></div></figure>
                        <figure><figcaption>Character geometry · {{ statusName(selected.status) }}</figcaption><img :src="api.frame('output',report.output_project,selected.name)" alt="Geometry corrected frame" /></figure>
                    </div>
                    <div v-if="selected.regions?.length" class="analysis-table-wrap">
                        <table class="scene-table analysis-table"><thead><tr><th>Track</th><th>Scale ratio</th><th>Reference</th><th>Proposed scale</th><th>Pose error before → after</th><th>Status / reason</th></tr></thead>
                            <tbody><tr v-for="region in selected.regions" :key="region.track"><td>{{ region.track }}</td><td>{{ num(region.scale_ratio) }}</td><td>{{ num(region.reference_ratio) }}</td><td>{{ num(region.scale_factor) }}</td><td>{{ num(region.error_before) }} → {{ num(region.error_after) }}</td><td :class="region.status==='review'?'review':'good'">{{ statusName(region.status) }} · {{ region.reason }}</td></tr></tbody>
                        </table>
                    </div>
                    <p v-else class="small muted">No confidently matched characters in this frame.</p>
                </template>
            </div>
        </section>
    </div>
</template>

<style scoped>
.geometry { display:grid; gap:16px; }
.geometry-grid { display:grid; grid-template-columns:minmax(0,1.25fr) minmax(0,1fr); gap:16px; }
.geometry-body { padding:20px; display:grid; gap:16px; min-width:0; }
.geometry-fields { display:grid; grid-template-columns:repeat(2,minmax(0,1fr)); gap:14px; }
.geometry-fields label,.geometry-body>label { display:grid; gap:7px; font-size:12px; }
.geometry-fields .wide { grid-column:1/-1; }
.geometry-fields .inline-check { display:flex; align-items:center; gap:8px; }
.inline-check input { width:auto; accent-color:#92d4bc; }
.geometry-actions { display:flex; justify-content:space-between; gap:8px; flex-wrap:wrap; align-items:center; }
.geometry-metrics { display:grid; grid-template-columns:repeat(4,minmax(0,1fr)); gap:12px; }
.geometry-log { white-space:pre-wrap; overflow-wrap:anywhere; overflow:auto; max-height:350px; font-size:12px; background:#11161d; padding:12px; border-radius:6px; }
.geometry-preview { display:grid; grid-template-columns:repeat(2,minmax(0,1fr)); gap:12px; }
.geometry-preview figure { margin:0; min-width:0; }
.geometry-preview img { width:100%; height:auto; display:block; border-radius:6px; }
.geometry-preview figcaption { font-size:12px; color:var(--muted); margin-bottom:8px; }
.pose-image { position:relative; overflow:hidden; }
.pose-box { position:absolute; border:2px solid #92d4bc; pointer-events:none; }
.pose-box.rejected { border-color:#ecbc91; }
.pose-box span { position:absolute; top:0; left:0; padding:2px 6px; font-size:11px; color:#11161d; background:#92d4bc; }
.pose-box.rejected span { background:#ecbc91; }
.good { color:#92d4bc; } .review { color:#ecbc91; }
@media(max-width:1000px) { .geometry-grid { grid-template-columns:1fr; } .geometry-metrics { grid-template-columns:repeat(2,minmax(0,1fr)); } }
@media(max-width:550px) { .geometry-fields,.geometry-preview { grid-template-columns:1fr; } }
</style>
