import type {FileImport} from "./session.js";

export type Decoder<T> = (value: unknown, label: string) => T;

export function object(value: unknown, label: string): Record<string, unknown> {
	if (typeof value !== "object" || value === null || Array.isArray(value)) {
		throw new Error(`${label} must be an object`);
	}

	return value as Record<string, unknown>;
}

export function string(value: unknown, label: string): string {
	if (typeof value !== "string") {
		throw new Error(`${label} must be a string`);
	}

	return value;
}

export function nonempty(value: unknown, label: string): string {
	const result = string(value, label);

	if (result.length === 0) {
		throw new Error(`${label} must not be empty`);
	}

	return result;
}

/** Report absent credentials without exposing a script stack trace to the user. */
export function requiredSecrets(secrets: Record<string, unknown>, names: readonly string[]): void {
	const missing = names.filter((name) => secrets[name] == null || secrets[name] === "");
	if (missing.length > 0) {
		throw `Missing downloader secrets: ${missing.join(", ")}. Configure this hostname via POST /downloader/secrets.`;
	}
}

export function number(value: unknown, label: string): number {
	if (typeof value !== "number" || !Number.isFinite(value)) {
		throw new Error(`${label} must be a finite number`);
	}

	return value;
}

export function boolean(value: unknown, label: string): boolean {
	if (typeof value !== "boolean") {
		throw new Error(`${label} must be a boolean`);
	}

	return value;
}

export function id(value: unknown, label: string): string {
	if (typeof value === "number") {
		if (!Number.isSafeInteger(value) || value < 0) {
			throw new Error(`${label} must be a safe integer ID`);
		}

		return String(value);
	}

	return nonempty(value, label);
}

export function decimalId(value: unknown, label: string): string {
	const result = id(value, label);

	// Matches decimal IDs, e.g. 123 in https://e621.net/posts/123.
	if (!/^\d+$/.test(result)) {
		throw new Error(`${label} must be a decimal ID`);
	}

	return result;
}

export function array<T>(
	value: unknown,
	decode: Decoder<T>,
	label: string
): T[] {
	if (!Array.isArray(value)) {
		throw new Error(`${label} must be an array`);
	}

	return value.map((entry: unknown, index: number) => decode(entry, `${label}[${index}]`));
}

export function nullish<T>(
	value: unknown,
	decode: Decoder<T>,
	label: string
): T | null {
	return value == null ? null : decode(value, label);
}

export function numeric(value: unknown, label: string): number {
	return number(typeof value === "string" ? Number(value) : value, label);
}

export function stringMap(value: unknown, label: string): Record<string, string[]> {
	return Object.fromEntries(
		Object.entries(object(value, label))
		.map(
			([name, entries]) => [
				name,
				array(entries, string, `${label}.${name}`)
			]
		)
	);
}

/** JSON dates arrive as strings; generated clients previously converted them to Date objects. */
export function date(value: unknown, label: string): string {
	const input = string(value, label);
	const timestamp = Date.parse(input);

	if (!Number.isFinite(timestamp)) {
		throw new Error(`${label} must be a valid date`);
	}

	return new Date(timestamp).toISOString();
}

export function filename(url: URL): string {
	return url.pathname.slice(url.pathname.lastIndexOf("/") + 1);
}

export function postFileUrls(post: URL, file: URL): FileImport["urls"] {
	return [
		{
			url: post.href,
			type: "post"
		},
		{
			url: file.href,
			type: "file"
		}
	];
}

/** Rejects HTTP errors. An unread body holds its host's connection slot, so it is canceled first. */
export async function requireOk(response: Response, description: string): Promise<void> {
	if (response.ok) return;

	await response.body?.cancel();
	throw new Error(`${description} returned HTTP ${response.status}`);
}

/** Keep status and parsing failures visible before reading the untrusted API payload. */
export async function jsonBody(
	response: Response,
	description: string,
	emptyBody = `${description} returned an empty body`
): Promise<unknown> {
	await requireOk(response, description);

	const body = await response.text();
	if (body.trim() === "") {
		throw new Error(emptyBody);
	}

	try {
		return JSON.parse(body);
	} catch {
		throw new Error(`${description} returned invalid JSON`);
	}
}

export async function parseJson<T>(
	response: Response,
	decode: Decoder<T>,
	description: string
): Promise<T> {
	return decode(await jsonBody(response, description), description);
}

export async function fetchJson<T>(
	url: URL,
	init: RequestInit,
	decode: Decoder<T>,
	description: string,
): Promise<T> {
	return parseJson(await fetch(url, init), decode, description);
}

/** Converts a source publication date to the import contract's Unix seconds. */
export function postedAt(value: unknown, label: string): number | undefined {
	if (value == null) return undefined;

	return Math.floor(Date.parse(date(value, label)) / 1000);
}
