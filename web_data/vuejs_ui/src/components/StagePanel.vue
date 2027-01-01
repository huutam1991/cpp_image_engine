<script setup>
import { computed, reactive, ref, watch } from 'vue'
import { stages } from '../workflow.js'

const props = defineProps({
    workspace: { type: Object, required: true },
    connected: Boolean,
    submitting: Boolean,
})
const emit = defineEmits(['submit'])
const stage = ref('download')
const form = reactive({
    url: '',
    video: '',
    extractProject: '',
    fps: 24,
    project: '',
    threshold: 0.15,
    output: '',
    max_frames: 24,
    long_edge: 1024,
    prompt: '',
})

const current = computed(() => stages.find((s) => s.key === stage.value))

watch(() => props.workspace.videos, (videos) =>
{
    if (!videos.includes(form.video))
    {
        form.video = videos[0] || ''
    }
}, { immediate: true })

watch(() => props.workspace.input_projects, (projects) =>
{
    if (!projects.includes(form.project))
    {
        form.project = projects[0] || ''
    }
}, { immediate: true })

watch(() => form.video, (video, old) =>
{
    const stem = (v) => v.replace(/\.[^.]+$/, '')
    if (!form.extractProject || form.extractProject === stem(old || ''))
    {
        form.extractProject = stem(video)
    }
})

watch(() => form.project, (project, old) =>
{
    if (!form.output || form.output === old)
    {
        form.output = project
    }
})

const validName = (value) => /^[A-Za-z0-9_-][A-Za-z0-9_.-]{0,179}$/.test(value)
const validInt = (value, low, high) => Number.isInteger(value) && value >= low && value <= high

const validation = computed(() =>
{
    if (stage.value === 'download')
    {
        return /^https:\/\/(?:(?:www\.|m\.)?youtube\.com\/watch\?|(?:www\.)?youtube\.com\/shorts\/|youtu\.be\/).+/.test(form.url.trim())
            ? '' : 'Enter a valid HTTPS YouTube video URL.'
    }

    if (stage.value === 'extract')
    {
        if (!props.workspace.videos.includes(form.video)) return 'Select an input video.'
        if (!validName(form.extractProject)) return 'Use a folder name with letters, numbers, underscores, hyphens or periods.'
        if (!validInt(form.fps, 1, 60)) return 'FPS must be between 1 and 60.'
        return ''
    }

    if (!props.workspace.input_projects.includes(form.project)) return 'Select a frame project.'

    if (stage.value === 'scene')
    {
        return typeof form.threshold === 'number' && form.threshold > 0 && form.threshold <= 1
            ? '' : 'Threshold must be greater than 0 and at most 1.'
    }

    if (!validName(form.output)) return 'Enter a valid output folder.'
    if (!validInt(form.max_frames, 0, 1000000)) return 'Frame limit must be 0–1,000,000.'
    if (!validInt(form.long_edge, 128, 2048) || form.long_edge % 32 !== 0) return 'Long edge must be a multiple of 32 between 128 and 2048.'
    if (new TextEncoder().encode(form.prompt).length > 16000) return 'Prompt is too long (16,000 UTF-8 bytes maximum).'
    return ''
})

function submit()
{
    if (validation.value || props.submitting || !props.connected)
    {
        return
    }

    const body = { stage: stage.value }

    if (stage.value === 'download')
    {
        Object.assign(body, { url: form.url.trim() })
    }
    else if (stage.value === 'extract')
    {
        Object.assign(body, { video: form.video, project: form.extractProject, fps: form.fps })
    }
    else if (stage.value === 'scene')
    {
        Object.assign(body, { project: form.project, threshold: form.threshold })
    }
    else
    {
        Object.assign(body, {
            project: form.project,
            output: form.output,
            max_frames: form.max_frames,
            long_edge: form.long_edge,
            prompt: form.prompt,
        })
    }

    emit('submit', body)
}
</script>

<template>
    <section class="panel workflow-panel">
        <div class="panel-heading">
            <div><h2>Pipeline</h2><p>Choose a processing step.</p></div>
            <span class="small muted">4 available</span>
        </div>

        <div class="stage-tabs" role="tablist" aria-label="Pipeline stages">
            <button v-for="(item, i) in stages" :key="item.key" type="button" role="tab"
                :aria-selected="stage === item.key" :class="{ selected: stage === item.key }"
                @click="stage = item.key">
                <span class="stage-number">{{ i + 1 }}</span>
                <span>{{ item.name }}</span>
            </button>
        </div>

        <form class="stage-form" @submit.prevent="submit">
            <div class="form-heading">
                <div><h3>{{ current.name }}</h3><p>{{ current.description }}</p></div>
                <code class="module-name">{{ current.module }}</code>
            </div>

            <template v-if="stage === 'download'">
                <label>YouTube URL
                    <input v-model="form.url" type="url" required maxlength="4096" placeholder="https://www.youtube.com/watch?v=…" />
                </label>
                <p class="field-note">Video only · original stream · no transcoding. Use videos you have permission to process.</p>
            </template>

            <template v-else-if="stage === 'extract'">
                <label>Input video
                    <select v-model="form.video" required>
                        <option disabled value="">No video available</option>
                        <option v-for="video in workspace.videos" :key="video" :value="video">{{ video }}</option>
                    </select>
                </label>
                <div class="form-row">
                    <label>Frame folder <input v-model.trim="form.extractProject" required placeholder="video_1" /></label>
                    <label>FPS <input v-model.number="form.fps" required type="number" min="1" max="60" step="1" /></label>
                </div>
                <p class="field-note">Output: input_image/{{ form.extractProject || '…' }} · {{ form.fps || '—' }} FPS</p>
            </template>

            <template v-else>
                <label>Input frame project
                    <select v-model="form.project" required>
                        <option disabled value="">No input project available</option>
                        <option v-for="project in workspace.input_projects" :key="project" :value="project">{{ project }}</option>
                    </select>
                </label>
                <template v-if="stage === 'scene'">
                    <label>Scene cut threshold
                        <input v-model.number="form.threshold" required type="number" min="0.001" max="1" step="0.001" />
                    </label>
                    <p class="field-note">Lower thresholds detect more cuts. Results are saved to scenes.csv.</p>
                </template>
                <template v-else>
                    <label>Output frame folder <input v-model.trim="form.output" required placeholder="video_1_anime" /></label>
                    <div class="form-row">
                        <label>Max frames <input v-model.number="form.max_frames" required type="number" min="0" max="1000000" step="1" /></label>
                        <label>Long edge (pixels)
                            <input v-model.number="form.long_edge" required type="number" min="128" max="2048" step="32" />
                        </label>
                    </div>
                    <p class="field-note">0 = all frames. Use 1024 for testing or 1920 for HD; exact dimensions depend on model alignment and source aspect ratio.</p>
                    <label>Prompt
                        <textarea v-model="form.prompt" rows="4" maxlength="16000" placeholder="Leave blank to use the C++ engine’s default cartoon prompt." />
                    </label>
                    <p v-if="workspace.output_projects.includes(form.output)" class="field-note warning">This output folder already exists. Use a new folder when changing generation settings.</p>
                </template>
            </template>
            <div class="form-footer">
                <span class="small muted">{{ validation || 'Jobs run sequentially in the C++ engine.' }}</span>
                <button class="primary" type="submit" :disabled="!connected || submitting || !!validation">
                    {{ submitting ? 'Submitting…' : 'Run ' + current.name.toLowerCase() }} <span aria-hidden="true">→</span>
                </button>
            </div>
        </form>
    </section>
</template>
