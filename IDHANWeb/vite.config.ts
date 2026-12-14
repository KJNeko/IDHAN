import {fileURLToPath} from 'node:url';
import {defineConfig} from 'vite';
import react from '@vitejs/plugin-react';
import {API_PREFIXES} from './src/api/prefixes';

const SERVER_TARGET = process.env.IDHAN_DEV_TARGET ?? 'http://127.0.0.1:16609';

const proxy = Object.fromEntries(API_PREFIXES.map((prefix) => [prefix, {
	target: SERVER_TARGET,
	changeOrigin: false,
	ws: prefix === '/events'
}]));

export default defineConfig({
	plugins: [react()],
	resolve: {alias: {'@idhan/client': fileURLToPath(new URL('../libs/ts/src/index.ts', import.meta.url))}},
	define: {'import.meta.env.IDHAN_DEV_TARGET': JSON.stringify(SERVER_TARGET)},
	server: {port: 5173, proxy},
	build: {outDir: 'dist', emptyOutDir: true, sourcemap: true},
});
