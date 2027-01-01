<script setup>
import { computed, onMounted, onUnmounted, ref, watch } from 'vue'
import { api } from '../api.js'
import { activeState, progress } from '../workflow.js'

const props = defineProps({
    workspace: { type: Object, required: true },
    connected: Boolean,
    submitting: Boolean,
    cancelling: Boolean,
    jobs: { type: Array, default: () => [] },
    detail: Object,
    preset: Object,
})
const emit = defineEmits(['submit', 'select', 'cancel', 'correct'])
const input = ref(props.preset?.input || '')
const output = ref(props.preset?.output || '')
const maxPairs = ref(24)
const edge = ref(640)
const threshold = ref(80)
const diagnostics = ref(true)
const report = ref(null)
const filter = ref('all')
const page = ref(0)
const size = 25
const selectedName = ref('')
const error = ref('')
const loading = ref(false)
const previewError = ref(false)
let timer
let controller
let serial = 0
let disposed = false

const latestJob = computed(() => props.jobs.find(j =>
    j.stage === 'consistency' && j.project === input.value && j.output === output.value))
const busy = computed(() => Boolean(latestJob.value && activeState(latestJob.value.state)))
const jobProgress = computed(() => latestJob.value ? progress(latestJob.value) : null)
const rows = computed(() => report.value?.rows ?? [])
const selected = computed(() => rows.value.find(row => row.name === selectedName.value) ?? rows.value[0] ?? null)
const total = computed(() => report.value?.filtered_total ?? 0)
const pages = computed(() => Math.max(1, Math.ceil(total.value / size)))
const previewUrl = computed(() => selected.value?.diagnostic && report.value
    ? api.consistencyPreview(input.value, output.value, report.value.run_id, selected.value.name) : '')
const log = computed(() => props.detail?.id === latestJob.value?.id ? props.detail?.log : '')
const number = (value, digits = 2) => value == null || !Number.isFinite(value) ? '—' : value.toFixed(digits)
const percent = value => value == null || !Number.isFinite(value) ? '—' : (value * 100).toFixed(1) + '%'

watch(() => props.workspace.input_projects, list =>
{
    if (!list.includes(input.value)) input.value = list[0] || ''
}, { immediate: true })
watch([input, () => props.workspace.output_projects], ([source, list]) =>
{
    if (!list.includes(output.value)) output.value = list.includes(source) ? source : list[0] || ''
}, { immediate: true })

watch(() => latestJob.value?.id, id =>
{
    if (id != null) emit('select', id)
}, { immediate: true })

async function reload()
{
    if (disposed || !input.value || !output.value) return
    controller?.abort()
    const current = ++serial
    controller = new AbortController()
    loading.value = true
    error.value = ''
    try
    {
        const data = await api.consistency(input.value, output.value, page.value * size, size, filter.value, controller.signal)
        if (disposed || current !== serial) return
        const newRun = report.value?.run_id !== data.run_id
        report.value = data
        if (page.value >= pages.value)
        {
            page.value = pages.value - 1
            return
        }
        if (newRun || !data.rows.some(row => row.name === selectedName.value))
        {
            selectedName.value = data.rows[0]?.name || ''
        }
    }
    catch (err)
    {
        if (disposed || current !== serial || err.name === 'AbortError') return
        if (err.status === 404)
        {
            report.value = null
        }
        else
        {
            error.value = err.message
        }
    }
    finally
    {
        if (!disposed && current === serial) loading.value = false
    }
}

watch([input, output], () =>
{
    ++serial
    controller?.abort()
    report.value = null
    loading.value = false
    error.value = ''
    selectedName.value = ''
    page.value = 0
    filter.value = 'all'
    reload()
}, { immediate: true })
watch([filter, page], reload)
watch(previewUrl, () => { previewError.value = false })
watch(() => props.connected, connected => { if (connected) reload() })

onMounted(() =>
{
    timer = setInterval(() =>
    {
        if (!loading.value && props.connected) reload()
    }, 2000)
})
onUnmounted(() =>
{
    disposed = true
    clearInterval(timer)
    controller?.abort()
})

function setFilter(value)
{
    page.value = 0
    filter.value = value
}

function run()
{
    if (busy.value || !props.connected || props.submitting || !input.value || !output.value) return
    emit('submit', {
        stage: 'consistency',
        project: input.value,
        output: output.value,
        max_pairs: Number(maxPairs.value),
        analysis_edge: Number(edge.value),
        min_score: Number(threshold.value),
        save_diagnostics: diagnostics.value,
    })
}
</script>

<template>
    <div class="consistency-layout">
        <div class="consistency-top">
            <section class="panel">
                <div class="panel-heading">
                    <div><h2>Motion &amp; quality analysis</h2><p>Compare consecutive original and generated frames within each scene.</p></div>
                    <code class="module-name">OpenCV / CPU</code>
                </div>
                <form class="stage-form" @submit.prevent="run">
                    <div class="form-row">
                        <label>Original project<select v-model="input" required><option value="" disabled>Select project</option><option v-for="p in workspace.input_projects" :key="p">{{ p }}</option></select></label>
                        <label>Generated project<select v-model="output" required><option value="" disabled>Select project</option><option v-for="p in workspace.output_projects" :key="p">{{ p }}</option></select></label>
                    </div>
                    <div class="analysis-settings">
                        <label>Max pairs<input v-model.number="maxPairs" required type="number" min="0" max="50000" step="1"></label>
                        <label>Analysis long edge<input v-model.number="edge" required type="number" min="160" max="1280" step="1"></label>
                        <label>Pass threshold<input v-model.number="threshold" required type="number" min="0" max="100" step="0.1"></label>
                    </div>
                    <p class="field-note">0 pairs limit = all available pairs (up to 50,000). Requires scenes.csv. Analysis resizing never changes your saved frames.</p>
                    <label class="analysis-check"><input v-model="diagnostics" type="checkbox"> Save motion arrows and residual heatmaps</label>
                    <div class="form-footer"><span class="small muted">No FLUX inference or frame modifications.</span><button type="submit" class="primary" :disabled="!connected || submitting || busy || !input || !output">Run analysis</button></div>
                </form>
            </section>
            <section class="panel analysis-job">
                <div class="panel-heading">
                    <div><h2>Analysis progress</h2><p>Live C++ worker status</p></div>
                    <span v-if="latestJob" class="status" :class="latestJob.state">{{ latestJob.state }}</span>
                </div>
                <div v-if="latestJob" class="job-detail">
                    <div class="progress-heading"><strong>Job #{{ latestJob.id }}</strong><span>{{ latestJob.progress_current }} / {{ latestJob.progress_total || '—' }} pairs</span></div>
                    <div class="progress-track"><div :class="{ indeterminate: jobProgress === null && busy }" :style="{ width: (jobProgress ?? 0) + '%' }"></div></div>
                    <div class="job-footer"><span class="small muted">{{ jobProgress === null ? 'Waiting for progress' : jobProgress + '%' }}</span><button v-if="busy" class="danger small-button" :disabled="cancelling || latestJob.state === 'cancelling'" @click="emit('cancel', latestJob.id)">Cancel</button></div>
                </div>
                <div v-else class="empty-state compact"><span>No analysis job for these projects.</span></div>
                <details v-if="latestJob" class="console analysis-console" open><summary>Worker log</summary><pre class="console-output">{{ log || 'Waiting for worker log…' }}</pre></details>
            </section>
        </div>
        <section class="panel">
            <div class="panel-heading">
                <div><h2>Latest consistency report</h2><p>Heuristic temporal score / 100 — not measured accuracy or aesthetic quality.</p></div>
                <div class="correction-actions">
                    <button class="secondary small-button" @click="reload" :disabled="!input || !output">Refresh report</button>
                    <button v-if="report?.complete && report.review > 0" class="primary small-button" @click="emit('correct', { input, baseline: output, frame: 'all' })">Auto Fix All</button>
                </div>
            </div>
            <div v-if="error" role="alert" class="analysis-alert">{{ error }}</div>
            <div v-if="!report" class="empty-state"><strong>{{ loading ? 'Reading report…' : 'No report available' }}</strong><span>Run analysis after scene detection and image generation.</span></div>
            <template v-else>
                <div class="analysis-results">
                    <div class="analysis-summary"><span>{{ report.complete ? 'Completed report' : 'Partial snapshot' }} · {{ report.processed_pairs }} / {{ report.total_pairs }} analyzed</span><span>Threshold {{ report.threshold }}/100 · Edge {{ report.analysis_edge }} px</span></div>
                    <div class="analysis-metrics">
                        <div><span>Mean score</span><strong>{{ number(report.mean_score, 1) }}</strong></div>
                        <div><span>Pass</span><strong class="analysis-pass">{{ report.pass }}</strong></div>
                        <div><span>Review</span><strong class="analysis-review">{{ report.review }}</strong></div>
                        <div><span>Uncertain</span><strong class="analysis-uncertain">{{ report.uncertain }}</strong></div>
                    </div>
                    <p class="small muted analysis-summary-line">Matched {{ report.matched_frames }}/{{ report.source_frames }} frames · {{ report.available_pairs }} available pairs · {{ report.skipped_scene_cuts }} matched scene cuts skipped · {{ report.missing_pairs }} missing pairs</p>
                    <div class="analysis-filter">
                        <label>Show results<select :value="filter" @change="setFilter($event.target.value)"><option value="all">All pairs</option><option value="review">Review</option><option value="uncertain">Uncertain</option><option value="pass">Pass</option></select></label>
                        <span class="muted small">{{ total }} matching pairs</span>
                    </div>
                    <div class="analysis-table-wrap">
                        <table class="scene-table analysis-table">
                            <thead><tr><th>Frame pair</th><th>Scene</th><th>Score</th><th>Status</th><th>Flow error (px)</th><th>Extra residual</th><th>Motion support</th></tr></thead>
                            <tbody>
                                <tr v-for="row in rows" :key="row.name" :class="{ 'analysis-selected': selected?.name === row.name }" @click="selectedName = row.name">
                                    <td><button class="text-button" @click="selectedName = row.name">{{ row.previous_frame }} → {{ row.frame }}</button></td><td>{{ row.scene_id }}</td><td>{{ number(row.score, 1) }}</td><td><span class="status" :class="'quality-' + row.status">{{ row.status }}</span></td><td>{{ number(row.motion_error_px) }}</td><td>{{ percent(row.excess_residual) }}</td><td>{{ percent(row.motion_coverage) }}</td>
                                </tr>
                            </tbody>
                        </table>
                        <div v-if="!rows.length" class="empty-state compact">{{ loading ? 'Loading pairs…' : 'No matching analyzed pairs.' }}</div>
                    </div>
                    <div class="pagination analysis-pagination"><button class="secondary small-button" :disabled="page === 0" @click="page--">Previous</button><span class="small muted">Page {{ page + 1 }} / {{ pages }}</span><button class="secondary small-button" :disabled="page + 1 >= pages" @click="page++">Next</button></div>
                </div>
                <div v-if="selected" class="analysis-inspector">
                    <div class="analysis-inspector-heading"><h3>Inspect pair {{ selected.previous_frame }} → {{ selected.frame }}</h3>
                        <div class="correction-actions"><code>{{ selected.name }}</code>
                            <button v-if="report.complete && selected.status === 'review'" class="primary small-button"
                                @click="emit('correct', { input, baseline: output, frame: selected.name })">Fix Selected Frame</button></div>
                    </div>
                    <div class="analysis-values">
                        <div><span>Original motion</span><strong>{{ number(selected.source_motion_px) }} px</strong></div>
                        <div><span>Generated motion</span><strong>{{ number(selected.generated_motion_px) }} px</strong></div>
                        <div><span>Horizontal drift (+right)</span><strong>{{ number(selected.horizontal_drift_px) }} px</strong></div>
                        <div><span>Vertical drift (+down)</span><strong>{{ number(selected.vertical_drift_px) }} px</strong></div>
                        <div><span>Original residual</span><strong>{{ percent(selected.source_residual) }}</strong></div>
                        <div><span>Generated residual</span><strong>{{ percent(selected.generated_residual) }}</strong></div>
                        <div><span>Warp support</span><strong>{{ percent(selected.warp_coverage) }}</strong></div>
                        <div><span>Motion support</span><strong>{{ percent(selected.motion_coverage) }}</strong></div>
                    </div>
                    <p class="small muted">Displacement is normalized to a 640-pixel long edge. Low reliable support is classified as uncertain.</p>
                    <figure v-if="previewUrl && !previewError" class="analysis-diagnostic"><img :src="previewUrl" alt="Four-panel diagnostic showing original optical flow, generated flow, warped prediction and residual heatmap" @error="previewError = true"><figcaption>Yellow arrows: motion direction (exaggerated). Heatmap: red = high prediction residual; blue = low; black = invalid warp.</figcaption></figure>
                    <p v-else class="small muted analysis-no-diagnostic">{{ previewError ? 'Diagnostic image unavailable.' : 'Diagnostics were disabled for this report.' }}</p>
                    <div class="comparison analysis-comparison">
                        <figure><figcaption>Original current frame</figcaption><div class="preview"><img :src="api.frame('input', input, selected.name)" alt="Original current frame"></div></figure>
                        <figure><figcaption>Generated current frame</figcaption><div class="preview"><img :src="api.frame('output', output, selected.name)" alt="Generated current frame"></div></figure>
                    </div>
                </div>
            </template>
        </section>
    </div>
</template>
