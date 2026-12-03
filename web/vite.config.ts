import * as fs from "node:fs";
import { URL, fileURLToPath } from "node:url";
// Plugins
// eslint-disable-next-line import/order
import vue from "@vitejs/plugin-vue";
import vuetify, { transformAssetUrls } from "vite-plugin-vuetify";

// Utilities
import { defineConfig, loadEnv } from "vite";
import { viteSingleFile } from "vite-plugin-singlefile";
import mockApi from "./mock/mockApi";

// Read main version from parent and write to .env, seems imposible to include it directly
const packageVersion = fs.readFileSync("../version", "utf8");
const envData = `VITE_APP_VERSION=${packageVersion}`;

fs.writeFileSync(".env", envData);

export default defineConfig(({ command, mode }) => {
  const env = loadEnv(mode, process.cwd(), "");

  return {
    plugins: [
      vue({
        template: { transformAssetUrls },
      }),
      vuetify({
        autoImport: true,
        styles: {
          configFile: "src/styles/settings.scss",
        },
      }),
      viteSingleFile(),
      // Entwicklung: MOCK=1 -> simulierte Engine, BREW_TARGET=http://192.168.4.1 -> Proxy zum ESP
      ...(command === "serve" && process.env.MOCK ? [mockApi()] : []),
      // {
      //   name: 'build-script',
      //   closeBundle() {
      //     if (command === 'build') {
      //       // add version to service worker, vite doesn't replace vars in js by default
      //       let swFile = fs.readFileSync('dist/sw.js', 'utf8');
      //       swFile = swFile.replaceAll('%VITE_APP_VERSION%', packageVersion);
      //       fs.writeFileSync('dist/sw.js', swFile);
      //     }
      //   },
      // },
    ],
    define: {
      "process.env": env,
    },
    resolve: {
      alias: {
        "@": fileURLToPath(new URL("./src", import.meta.url)),
      },
      extensions: [".js", ".json", ".jsx", ".mjs", ".ts", ".tsx", ".vue"],
    },
    server: {
      port: 3000,
      proxy:
        command === "serve" && !process.env.MOCK
          ? {
              "/api": {
                target: process.env.BREW_TARGET ?? "http://brewengine",
                changeOrigin: true,
                // Origin und Cookies (von localhost) entfernen: die Engine lehnt fremde Origins ab
                // und hat eine begrenzte Headerlänge
                configure: (proxy: any) =>
                  proxy.on("proxyReq", (r: any) => {
                    r.removeHeader("origin");
                    r.removeHeader("cookie");
                    r.removeHeader("referer");
                  }),
              },
            }
          : undefined,
    },
    css: {
      preprocessorOptions: {
        sass: {
          api: "modern",
        },
        scss: {
          api: "modern-compiler", // or "modern"
        },
      },
    },
    // build: {
    //   rollupOptions: {
    //     output: {
    //       manualChunks: undefined,
    //     },
    //   },
    // },
  };
});
