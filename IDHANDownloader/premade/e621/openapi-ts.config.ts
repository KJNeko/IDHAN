import type {UserConfig} from "@hey-api/openapi-ts";

// The bundler loads this from CMake's npm directory, so it must not import npm packages at runtime.
export default {
	input: "./openapi.yaml",
	output: "generated/api",
	plugins: [
		"@hey-api/typescript",
		"@hey-api/client-fetch",
		"@hey-api/sdk",
	],
} satisfies UserConfig;
