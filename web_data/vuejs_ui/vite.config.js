import { defineConfig } from 'vite'
import vue from '@vitejs/plugin-vue'

// Development only: production is served directly by the C++ HTTP server.
const backend = process.env.IMAGE_ENGINE_API || 'http://127.0.0.1:8080'

export default defineConfig({
    plugins: [vue()],
    base: '/',
    build: {
        outDir: 'dist',
        emptyOutDir: true,
    },
    server: {
        host: '127.0.0.1',
        port: 5173,
        strictPort: true,
        proxy: {
            '/api': {
                target: backend,
                changeOrigin: true,
                configure(proxy)
                {
                    proxy.on('proxyReq', (proxyReq, req) =>
                    {
                        // The C++ server rejects mismatched Origin/Host.
                        // Rewrite only requests originating in this local dev UI.
                        if (['http://localhost:5173', 'http://127.0.0.1:5173']
                            .includes(req.headers.origin))
                        {
                            proxyReq.setHeader('Origin', new URL(backend).origin)
                        }
                    })
                },
            },
        },
    },
})
