import type {DownloaderGenerator, DownloaderGeneratorParameter, GeneratorParameters} from '../../api/types';
import {parseNewlineUrlList} from './urlList';

export type RawParameters = Record<string, string>;

export function generatorLabel(generator: DownloaderGenerator): string {
	const name = generator.generator.replace(/[_-]+/g, ' ');
	return `${generator.parser} · ${name.charAt(0).toUpperCase()}${name.slice(1)}`;
}

export function defaultParameters(parameters: readonly DownloaderGeneratorParameter[]): RawParameters {
	return Object.fromEntries(parameters.map((parameter) => [
		parameter.key,
		parameter.default_value === undefined ? '' : String(parameter.default_value),
	]));
}

/** Converts form text to request values. Empty optional fields are omitted. Throws on invalid input. */
export function parseParameters(
	parameters: readonly DownloaderGeneratorParameter[],
	raw: RawParameters,
): GeneratorParameters {
	const parsed: GeneratorParameters = {};

	for (const parameter of parameters) {
		const text = (raw[parameter.key] ?? '').trim();
		if (text.length === 0) {
			if (parameter.optional) continue;
			throw new Error(`${parameter.name} is required.`);
		}

		if (parameter.type !== 'integer') {
			const matchesPattern = parameter.pattern === undefined || new RegExp(`^(?:${parameter.pattern})$`).test(text);
			if (!matchesPattern) throw new Error(`${parameter.name} does not match ${parameter.pattern}.`);
			parsed[parameter.key] = text;
			continue;
		}

		const value = Number(text);
		if (!Number.isInteger(value)) throw new Error(`${parameter.name} must be a whole number.`);

		const belowMinimum = parameter.minimum !== undefined && value < parameter.minimum;
		const aboveMaximum = parameter.maximum !== undefined && value > parameter.maximum;
		if (belowMinimum || aboveMaximum) {
			throw new Error(`${parameter.name} must be between ${parameter.minimum} and ${parameter.maximum}.`);
		}
		parsed[parameter.key] = value;
	}

	return parsed;
}

export interface ParameterLines {
	/** One form value set per line, in input order with repeated lines dropped. */
	rows: RawParameters[];
	/** The field that listed several values, if any. */
	listKey?: string;
}

/**
 * Splits newline delimited form text into one value set per line. Only one field may list several values;
 * every other field is shared by all rows.
 */
export function expandParameterLines(
	parameters: readonly DownloaderGeneratorParameter[],
	raw: RawParameters,
): ParameterLines {
	const lines = parameters.map((parameter) => ({
		parameter,
		values: [...new Set(parseNewlineUrlList(raw[parameter.key] ?? ''))],
	}));

	const lists = lines.filter(({values}) => values.length > 1);
	if (lists.length > 1) {
		const names = lists.map(({parameter}) => parameter.name).join(', ');
		throw new Error(`Only one field can list several values, but ${names} each have more than one line.`);
	}

	const shared: RawParameters = Object.fromEntries(lines.map(({
		                                                            parameter,
		                                                            values
	                                                            }) => [parameter.key, values[0] ?? '']));
	const [list] = lists;
	if (!list) return {rows: [shared]};

	const rows = list.values.map((value) => ({...shared, [list.parameter.key]: value}));
	return {rows, listKey: list.parameter.key};
}

export function formatParameters(
	parameters: GeneratorParameters,
	definitions?: readonly DownloaderGeneratorParameter[],
): string {
	const entries = Object.entries(parameters);
	if (definitions) {
		if (entries.length === 1) return String(entries[0]![1]);
		return entries.map(([key, value]) => `${definitions.find((definition) => definition.key === key)?.name ?? key}: ${value}`)
		.join(' · ');
	}
	return entries.map(([key, value]) => `${key}=${value}`).join(' · ');
}

export function GeneratorParameterFields({parameters, values, disabled, multiline, onChange}: {
	parameters: readonly DownloaderGeneratorParameter[];
	values: RawParameters;
	disabled?: boolean;
	/** Text fields become textareas that take one value per line. */
	multiline?: boolean;
	onChange: (values: RawParameters) => void;
}) {
	if (parameters.length === 0) return <p className="metadata">This generator takes no parameters.</p>;

	return (
		<div className="form-grid">
			{parameters.map((parameter) => {
				const isInteger = parameter.type === 'integer';
				const fallback = parameter.default_value === undefined ? undefined : String(parameter.default_value);

				if (multiline && !isInteger) {
					return (
						<label key={parameter.key}>
							<span>{parameter.name}{parameter.optional ? '' : ' *'}</span>
							<textarea
								rows={3}
								value={values[parameter.key] ?? ''}
								placeholder={fallback ?? 'One value per line'}
								disabled={disabled}
								spellCheck={false}
								onChange={(event) => onChange({...values, [parameter.key]: event.target.value})}
							/>
						</label>
					);
				}

				return (
					<label key={parameter.key}>
						<span>{parameter.name}{parameter.optional ? '' : ' *'}</span>
						<input
							type={isInteger ? 'number' : 'text'}
							min={isInteger ? parameter.minimum : undefined}
							max={isInteger ? parameter.maximum : undefined}
							value={values[parameter.key] ?? ''}
							placeholder={fallback}
							disabled={disabled}
							spellCheck={false}
							onChange={(event) => onChange({...values, [parameter.key]: event.target.value})}
						/>
					</label>
				);
			})}
		</div>
	);
}
