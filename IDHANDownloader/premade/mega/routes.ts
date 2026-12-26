import type {BoundURLClass} from "../packages/sdk/url-class.js";

export class SharedParams {
}

export const urlClasses = [
	{
		id: 'mega',
		version: 1,
		parser: 'mega',
		hosts: [
			'mega.nz',
			'mega.co.nz',
			{
				host: '*.userstorage.mega.co.nz',
				requestRate: {concurrency: 4}
			}
		],
		requestRate: false,
		url_patterns: [{
			name: 'Shared file or folder',
			generator: 'shared',
			patterns:
				[{pathname: '/file/:id', hash: '*'}, {pathname: '/folder/:id', hash: '*'}, {pathname: '/', hash: '*'}]
		}]
	}
] as const satisfies readonly BoundURLClass<"shared">[];
