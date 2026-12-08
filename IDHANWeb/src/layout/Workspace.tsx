import {useCallback, useMemo} from 'react';
import {DockviewReact, type DockviewReadyEvent, type DockviewTheme} from 'dockview-react';
import 'dockview/dist/styles/dockview.css';
import {hasPanel} from '../panels/registry';
import {buildComponents} from './panelComponents';
import {type PanelPosition, useLayoutStore} from './store';

const theme: DockviewTheme = {name: 'idhan', className: 'dockview-theme-idhan', gap: 4};

function seedDefaultLayout(add: (type: string, position?: PanelPosition) => string | null): void {
	const search = add('search');
	const grid = add('grid', search ? {referencePanel: search, direction: 'right'} : undefined);
	const viewer = add('media-viewer', grid ? {referencePanel: grid, direction: 'right'} : undefined);
	const info = add('record-info', viewer ? {referencePanel: viewer, direction: 'below'} : undefined);
	if (info) add('tag-editor', {referencePanel: info, direction: 'within'});
}

export function Workspace() {
	const generation = useLayoutStore((s) => s.generation);
	const setApi = useLayoutStore((s) => s.setApi);
	const setEngineTree = useLayoutStore((s) => s.setEngineTree);

	const components = useMemo(() => {
		const {doc} = useLayoutStore.getState();
		const unknown = new Set(Object.values(doc.panels).map((panel) => panel.type).filter((type) => !hasPanel(type)));
		return buildComponents([...unknown]);
	}, [generation]);

	const onReady = useCallback(
		(event: DockviewReadyEvent) => {
			const api = event.api;
			setApi(api);

			const {doc} = useLayoutStore.getState();
			if (doc.engine.tree) {
				try {
					api.fromJSON(doc.engine.tree);
				} catch {
					api.clear();
				}
			}
			if (api.panels.length === 0) seedDefaultLayout(useLayoutStore.getState().addPanel);

			api.onDidLayoutChange(() => setEngineTree(api.toJSON()));
		},
		[setApi, setEngineTree],
	);

	return (
		<div className="workspace">
			<DockviewReact key={generation} components={components} onReady={onReady} theme={theme}/>
		</div>
	);
}
