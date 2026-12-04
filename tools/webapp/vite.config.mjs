import { defineConfig } from 'vite';
import fs from 'node:fs';
import path from 'node:path';
import { fileURLToPath } from 'node:url';

const __dirname = path.dirname(fileURLToPath(import.meta.url));
const verPath = path.resolve(__dirname, '../../VERSION');
const VERSION = fs.existsSync(verPath) ? fs.readFileSync(verPath, 'utf8').trim() : '2.0.0';

export default defineConfig(({ mode }) => {
  const single = mode === 'single' || process.env.VITE_SINGLE === '1';
  const lang = process.env.VITE_LANG === 'ru' ? 'ru' : 'en';

  return {
    root: __dirname,
    base: single ? './' : '/',
    define: {
      __TENGEN_VERSION__: JSON.stringify(VERSION),
      __TENGEN_LANG__: JSON.stringify(lang),
    },
    build: {
      outDir: single ? 'dist_single' : 'dist',
      emptyOutDir: true,
      target: 'es2020',
      minify: 'esbuild',
      cssCodeSplit: !single,
      assetsInlineLimit: 0,
      modulePreload: single ? false : { polyfill: false },
      rollupOptions: {
        input: path.resolve(__dirname, 'index.html'),
        output: single
          ? {
              format: 'iife',
              name: 'TengenApp',
              inlineDynamicImports: true,
              entryFileNames: 'assets/bundle.js',
              assetFileNames: 'assets/[name][extname]',
            }
          : {
              entryFileNames: 'assets/app-[hash].js',
              chunkFileNames: 'assets/[name]-[hash].js',
              assetFileNames: 'assets/[name]-[hash][extname]',
              manualChunks(id) {
                const norm = id.replace(/\\/g, '/');
                if (norm.includes('/src/data/astro_data.js')) return 'astro';
                if (norm.includes('/i18n/') || norm.includes('/src/core/i18n.js')) return 'i18n';
                return undefined;
              },
            },
      },
    },
  };
});
