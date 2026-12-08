import {describe, expect, it} from 'vitest';
import type {DownloaderGeneratorParameter} from '../../api/types';
import {defaultParameters, expandParameterLines, formatParameters, parseParameters} from './generatorParameters';

const parameters: DownloaderGeneratorParameter[] = [
	{key: 'tags', name: 'Tags', type: 'string', optional: false},
	{key: 'limit', name: 'Limit', type: 'integer', optional: true, minimum: 1, maximum: 100, default_value: 20},
	{key: 'user', name: 'User', type: 'string', optional: true, pattern: '[0-9]+'},
];

describe('generator parameters', () => {
	it('fills defaults as text', () => {
		expect(defaultParameters(parameters)).toEqual({tags: '', limit: '20', user: ''});
	});

	it('converts integers and omits empty optional fields', () => {
		expect(parseParameters(parameters, {tags: ' cat ', limit: '5', user: ''})).toEqual({tags: 'cat', limit: 5});
	});

	it('rejects missing, out of range, and mismatched values', () => {
		expect(() => parseParameters(parameters, {tags: ''})).toThrow('Tags is required.');
		expect(() => parseParameters(parameters, {tags: 'a', limit: '0'})).toThrow();
		expect(() => parseParameters(parameters, {tags: 'a', limit: '1.5'})).toThrow();
		expect(() => parseParameters(parameters, {tags: 'a', user: '12a'})).toThrow();
	});

	it('expands one listed field into a row per line and shares the others', () => {
		const lines = expandParameterLines(parameters, {tags: 'cat\n\n  dog \r\ncat\nfox', limit: '5', user: ''});
		expect(lines.listKey).toBe('tags');
		expect(lines.rows).toEqual([
			{tags: 'cat', limit: '5', user: ''},
			{tags: 'dog', limit: '5', user: ''},
			{tags: 'fox', limit: '5', user: ''},
		]);
	});

	it('keeps a single row when no field lists several values', () => {
		expect(expandParameterLines(parameters, {tags: ' cat \n', limit: '', user: ''}))
		.toEqual({rows: [{tags: 'cat', limit: '', user: ''}]});
	});

	it('rejects several fields that each list values', () => {
		expect(() => expandParameterLines(parameters, {tags: 'cat\ndog', limit: '', user: '1\n2'}))
		.toThrow('Only one field can list several values, but Tags, User each have more than one line.');
	});

	it('formats parameters for display', () => {
		expect(formatParameters({tags: 'cat', limit: 5})).toBe('tags=cat · limit=5');
	});
});
