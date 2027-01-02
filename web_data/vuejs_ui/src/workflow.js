export const DEFAULT_SAMPLING_STEPS = 16
export const MAX_SAMPLING_STEPS = 100
export const validSamplingSteps = value => Number.isInteger(value) && value >= 1 && value <= MAX_SAMPLING_STEPS

export const stages = [
    { key: 'download', name: 'Download video', module: 'VideoDownloader', description: 'Save the highest available video stream.' },
    { key: 'extract', name: 'Extract frames', module: 'VideoFrameExtractor', description: 'Export lossless PNG frames at the original resolution.' },
    { key: 'scene', name: 'Detect scenes', module: 'SceneDetector', description: 'Find scene boundaries before image generation.' },
    { key: 'batch', name: 'Generate images', module: 'BatchImageGenerator', description: 'Convert frames to illustrated images with FLUX.' },
]

export const stageName = (key) => key === 'local_scan' ? 'Scan local regions' : key === 'local_repair' ? 'Repair local regions' : key === 'geometry' ? 'Character geometry' : key === 'segmentation' ? 'Foreground / background' : key === 'adaptive' ? 'Adaptive keyframes' : key === 'propagate' ? 'Propagate keyframes' : key === 'correction' ? 'Correct frames' : key === 'consistency' ? 'Analyze consistency' : (stages.find((s) => s.key === key)?.name ?? key)
export const activeState = (state) => ['queued', 'running', 'cancelling'].includes(state)

export function progress(job)
{
    if (job.state === 'completed')
    {
        return 100
    }

    if (!job.progress_total)
    {
        return null
    }

    return Math.max(0, Math.min(100, Math.round(100 * job.progress_current / job.progress_total)))
}
