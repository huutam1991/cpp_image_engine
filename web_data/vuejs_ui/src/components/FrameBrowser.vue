<script setup>
import { computed, nextTick, ref, watch } from 'vue'
import { api } from '../api.js'
import FrameSequencePlayer from './FrameSequencePlayer.vue'

const props = defineProps({ workspace: Object })
const emit = defineEmits(['refresh'])

const mode = ref('browse')
const player = ref(null)
const inputProject = ref('')
const outputProject = ref('')
const kind = ref('input')
const page = ref(0)
const limit = 12
const total = ref(0)
const frames = ref([])
const scenes = ref([])
const selected = ref('')
const loading = ref(false)
const sceneMessage = ref('')
const error = ref('')
const inputError = ref(false)
const outputError = ref(false)
const refresh = ref(0)
let frameRequest = 0
let sceneRequest = 0

const project = computed(() => kind.value === 'input' ? inputProject.value : outputProject.value)
const pages = computed(() => Math.max(1, Math.ceil(total.value / limit)))

watch(() => props.workspace.input_projects, (items) =>
{
    if (!items.includes(inputProject.value)) inputProject.value = items[0] || ''
}, { immediate: true })

watch(() => props.workspace.output_projects, (items) =>
{
    if (!items.includes(outputProject.value))
    {
        outputProject.value = items.includes(inputProject.value) ? inputProject.value : (items[0] || '')
    }
}, { immediate: true })

watch(inputProject, (value, old) =>
{
    if ((!outputProject.value || outputProject.value === old) && props.workspace.output_projects.includes(value))
    {
        outputProject.value = value
    }
})

watch([project, kind], () =>
{
    page.value = 0
    selected.value = ''
})

watch([project, kind, page, refresh], async () =>
{
    const token = ++frameRequest
    error.value = ''
    loading.value = true
    frames.value = []
    total.value = 0

    if (!project.value)
    {
        selected.value = ''
        loading.value = false
        return
    }

    try
    {
        const data = await api.frames(kind.value, project.value, page.value * limit, limit)
        if (token !== frameRequest) return

        total.value = data.total
        frames.value = data.items
        if (page.value >= pages.value)
        {
            page.value = pages.value - 1
            return
        }
        if (!frames.value.some((frame) => frame.name === selected.value))
        {
            selected.value = frames.value[0]?.name || ''
        }
        inputError.value = false
        outputError.value = false
    }
    catch (err)
    {
        if (token === frameRequest)
        {
            selected.value = ''
            error.value = err.message
        }
    }
    finally
    {
        if (token === frameRequest) loading.value = false
    }
}, { immediate: true })

watch([inputProject, refresh], async () =>
{
    const token = ++sceneRequest
    scenes.value = []
    sceneMessage.value = ''

    if (!inputProject.value) return

    try
    {
        const items = await api.scenes(inputProject.value)
        if (token === sceneRequest) scenes.value = items
    }
    catch (err)
    {
        if (token === sceneRequest)
        {
            sceneMessage.value = err.status === 404 ? 'Run scene detection to display the scene manifest.' : err.message
        }
    }
}, { immediate: true })

watch([selected, inputProject, outputProject, refresh], () =>
{
    inputError.value = false
    outputError.value = false
})

const original = computed(() => selected.value && inputProject.value
    ? api.frame('input', inputProject.value, selected.value) + '?v=' + refresh.value : '')
const cartoon = computed(() => selected.value && outputProject.value
    ? api.frame('output', outputProject.value, selected.value) + '?v=' + refresh.value : '')

async function jumpToScene(scene)
{
    if (!inputProject.value) return

    if (mode.value === 'playback')
    {
        player.value?.seekScene(scene.start_frame, scene.end_frame)
        return
    }

    kind.value = 'input'
    // The source switch resets the page; set the target after that watcher.
    await nextTick()
    page.value = Math.floor(scene.start_frame / limit)
    await nextTick()
    selected.value = 'frame_' + String(scene.start_frame).padStart(8, '0') + '.png'
}

function reload()
{
    emit('refresh')
    refresh.value++
}
</script>

<template>
    <div class="browser-layout">
        <section class="panel frame-panel">
            <div class="panel-heading">
                <div><h2>Frame explorer</h2><p>Compare the same frame in the source and generated sequence.</p></div>
                <button class="secondary" @click="reload">Refresh</button>
            </div>

            <div class="frame-controls">
                <label>Original project
                    <select v-model="inputProject">
                        <option value="">Select input</option>
                        <option v-for="item in workspace.input_projects" :key="item">{{ item }}</option>
                    </select>
                </label>
                <label>Generated project
                    <select v-model="outputProject">
                        <option value="">Select output</option>
                        <option v-for="item in workspace.output_projects" :key="item">{{ item }}</option>
                    </select>
                </label>
            </div>

            <div class="frame-mode">
                <div class="segmented" role="group" aria-label="Frame explorer mode">
                    <button :class="{ selected: mode === 'browse' }" :aria-pressed="mode === 'browse'" @click="mode = 'browse'">Browse frames</button>
                    <button :class="{ selected: mode === 'playback' }" :aria-pressed="mode === 'playback'" @click="mode = 'playback'">Playback</button>
                </div>
            </div>

            <FrameSequencePlayer v-if="mode === 'playback'" ref="player"
                :input-project="inputProject" :output-project="outputProject"
                :initial-frame="selected" :revision="refresh" />

            <template v-else>
            <div class="comparison-title"><span>Frame comparison</span><code>{{ selected || '—' }}</code></div>
            <div class="comparison">
                <figure>
                    <figcaption>Original</figcaption>
                    <div class="preview">
                        <img v-if="original && !inputError" :key="original" :src="original" alt="Original frame" @error="inputError = true" />
                        <span v-else>{{ selected ? 'Original unavailable' : 'Select a frame' }}</span>
                    </div>
                </figure>
                <figure>
                    <figcaption>Generated</figcaption>
                    <div class="preview">
                        <img v-if="cartoon && !outputError" :key="cartoon" :src="cartoon" alt="Generated frame" @error="outputError = true" />
                        <span v-else>{{ selected ? 'Frame not available in output' : 'Select a frame' }}</span>
                    </div>
                </figure>
            </div>

            <div class="gallery-heading">
                <div class="segmented" aria-label="Frame source">
                    <button :class="{ selected: kind === 'input' }" @click="kind = 'input'">Original</button>
                    <button :class="{ selected: kind === 'output' }" @click="kind = 'output'">Generated</button>
                </div>
                <span class="small muted">{{ total.toLocaleString() }} frames</span>
            </div>

            <p v-if="error" class="error-box">{{ error }}</p>
            <div v-else-if="loading" class="empty-state compact">Loading frames…</div>
            <div v-else-if="!frames.length" class="empty-state compact">No frames in this folder.</div>
            <div v-else class="frame-grid">
                <button v-for="frame in frames" :key="frame.name" class="frame-card"
                    :class="{ 'frame-selected': selected === frame.name }" @click="selected = frame.name">
                    <img :src="frame.url + '?v=' + refresh" :alt="frame.name" loading="lazy" />
                    <span>{{ frame.name.slice(6, 14) }}</span>
                </button>
            </div>

            <div class="pagination">
                <button class="secondary small-button" :disabled="page === 0 || loading" @click="page--">← Previous</button>
                <span class="small muted">Page {{ page + 1 }} / {{ pages }}</span>
                <button class="secondary small-button" :disabled="page >= pages - 1 || loading" @click="page++">Next →</button>
            </div>
            </template>
        </section>

        <section class="panel scenes-panel">
            <div class="panel-heading"><div><h2>Scenes</h2><p>{{ inputProject || 'No input selected' }}</p></div><span class="small muted">{{ scenes.length }} scenes</span></div>
            <div v-if="!scenes.length" class="empty-state compact">{{ sceneMessage || 'No scene manifest available.' }}</div>
            <div v-else class="scene-table-wrap">
                <table class="scene-table">
                    <thead><tr><th>Scene</th><th>Frame range</th><th>Cut score</th></tr></thead>
                    <tbody>
                        <tr v-for="scene in scenes" :key="scene.scene_id">
                            <td><button class="text-button" @click="jumpToScene(scene)">Scene {{ scene.scene_id }}</button></td>
                            <td>{{ scene.start_frame }}–{{ scene.end_frame }}</td>
                            <td>{{ scene.cut_score.toFixed(3) }}</td>
                        </tr>
                    </tbody>
                </table>
            </div>
        </section>
    </div>
</template>
