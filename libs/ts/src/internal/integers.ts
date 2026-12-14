export function checkRecordID(id: number): void {
	if (!Number.isInteger(id) || id < 1 || id > 2147483647)
		throw new RangeError('Record ID must be an integer between 1 and 2147483647');
}

type Container = Record<string, unknown>;

export interface IntegerFields {
	keys: readonly string[];
	include?: (parent: Container, key: string) => boolean;
	format?: 'bigint' | 'string';
}

const hasSource = JSON.parse('0', (_key, _value, context?: { source?: string }) => context?.source === '0');

// Older runtimes do not pass the original token to JSON.parse revivers. Quote only
// long integer literals for the requested keys, skipping complete JSON strings.
function preserveDigits(text: string, keys: readonly string[]): string {
	return text.replace(/"(?:[^"\\]|\\.)*"(?:\s*:\s*-?\d{16,}(?=\s*[,}]))?/g, token => {
		if (token.endsWith('"')) return token;
		const separator = token.lastIndexOf(':');
		const key = JSON.parse(token.slice(0, separator));
		if (!keys.includes(key)) return token;
		return token.slice(0, separator + 1) + '"' + token.slice(separator + 1).trim() + '"';
	});
}

export function parseIntegers<T>(text: string, fields: IntegerFields): T {
	const {keys, include, format} = fields;
	const asString = format === 'string';

	function revive(this: Container, key: string, value: unknown, context?: { source?: string }) {
		if (value == null || !keys.includes(key) || include?.(this, key) === false)
			return value;

		// Never construct a bigint from a rounded number.
		if (typeof value === 'number' && Number.isSafeInteger(value))
			return asString ? String(value) : BigInt(value);

		const digits = typeof value === 'string' ? value : context?.source;
		if (digits === undefined || !/^-?\d+$/.test(digits))
			throw new RangeError(`Invalid integer for ${key}`);

		return asString ? digits : BigInt(digits);
	}

	return JSON.parse(hasSource ? text : preserveDigits(text, keys), revive);
}
