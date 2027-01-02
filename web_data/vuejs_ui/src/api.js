export class ApiError extends Error
{
    constructor(message, status)
    {
        super(message)
        this.status = status
    }
}

async function request(path, method = 'GET', body, signal)
{
    const options = { method, cache: 'no-store', signal }

    if (method === 'POST')
    {
        options.headers = {
            'Content-Type': 'application/json',
            'X-Image-Engine': '1',
        }
        options.body = JSON.stringify(body ?? {})
    }

    const response = await fetch('/api' + path, options)
    const text = await response.text()
    let data

    try
    {
        data = JSON.parse(text)
    }
    catch
    {
        throw new ApiError(
            'Expected JSON from the C++ server. Check the server URL and port.',
            response.status,
        )
    }

    if (!response.ok)
    {
        throw new ApiError(data.error || 'HTTP ' + response.status, response.status)
    }

    return data
}

const name = encodeURIComponent

export const api = {
    health: () => request('/health'),
    workspace: () => request('/workspace'),
    video: video => '/api/video/' + name(video),
    videoInfo: (video, signal) => request('/video-info/' + name(video), 'GET', undefined, signal),
    frameRate: (project, signal) => request('/frame-rate/' + name(project), 'GET', undefined, signal),
    jobs: () => request('/jobs'),
    job: (id) => request('/jobs/' + id),
    submit: (body) => request('/jobs', 'POST', body),
    cancel: (id) => request('/jobs/' + id + '/cancel', 'POST', {}),
    consistency: (input, output, offset, limit, filter, signal) =>
        request('/consistency/' + name(input) + '/' + name(output) + '?offset=' + offset + '&limit=' + limit + '&filter=' + name(filter), 'GET', undefined, signal),
    workers: (output, signal) => request('/workers/' + name(output), 'GET', undefined, signal),
    releaseWorker: (output, id) => request('/workers/' + name(output) + '/' + name(id) + '/release', 'POST', {}),
    propagation: (output, offset = 0, limit = 25, signal) =>
        request('/propagation/' + name(output) + '?offset=' + offset + '&limit=' + limit, 'GET', undefined, signal),
    geometry: (output, offset = 0, limit = 25, signal) =>
        request('/geometry/' + name(output) + '?offset=' + offset + '&limit=' + limit, 'GET', undefined, signal),
    segmentation: (output, offset = 0, limit = 25, signal) =>
        request('/segmentation/' + name(output) + '?offset=' + offset + '&limit=' + limit, 'GET', undefined, signal),
    segmentationMask: (output, frame) => '/api/segmentation/' + name(output) + '/mask/' + name(frame),
    adaptive: (output, offset = 0, limit = 25, signal) =>
        request('/adaptive/' + name(output) + '?offset=' + offset + '&limit=' + limit, 'GET', undefined, signal),
    correction: (output, offset = 0, limit = 25, signal) =>
        request('/corrections/' + name(output) + '?offset=' + offset + '&limit=' + limit, 'GET', undefined, signal),
    consistencyPreview: (input, output, run, filename) =>
        '/api/consistency/' + name(input) + '/' + name(output) + '/preview/' + name(run) + '/' + name(filename),
    localRegions: (input, baseline, offset = 0, limit = 50, filter = 'flagged', signal) =>
        request('/local-regions/' + name(input) + '/' + name(baseline) + '?offset=' + offset + '&limit=' + limit + '&filter=' + name(filter), 'GET', undefined, signal),
    localCorrection: (output, signal) =>
        request('/local-correction/' + name(output) + '?offset=0&limit=200', 'GET', undefined, signal),
    scenes: (project) => request('/scenes/' + name(project)),
    frames: (kind, project, offset = 0, limit = 12, signal) =>
        request('/frames/' + kind + '/' + name(project) + '?offset=' + offset + '&limit=' + limit, 'GET', undefined, signal),
    frame: (kind, project, filename) =>
        '/api/frame/' + kind + '/' + name(project) + '/' + name(filename),
}
