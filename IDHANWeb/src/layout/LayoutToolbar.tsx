import {type ChangeEvent, type SyntheticEvent, useEffect, useMemo, useRef, useState} from 'react';
import {api} from '../api/client';
import type {PanelDefinition} from '../host/types';
import {listPanels} from '../panels/registry';
import {useLayoutStore} from './store';

const PANEL_GROUPS = [
	{title: 'Browse', types: ['search', 'grid', 'compact-grid', 'media-viewer']},
	{title: 'Record details', types: ['record-info', 'file-relationships', 'tag-editor', 'url-list', 'notes']},
	{title: 'Tags', types: ['tag-domain-manager', 'tag-relationships']},
	{title: 'Import', types: ['import', 'advanced-import', 'downloads', 'subscriptions', 'recommended-subscriptions']},
	{title: 'Embeddings', types: ['embedding-search', 'embedding-compare', 'embeddings']},
	{
		title: 'Administration',
		types: ['cluster-manager', 'job-monitor', 'downloader-secrets', 'sunburst-stats', 'log-viewer'],
	},
] as const;

function groupPanels(panels: PanelDefinition[]): Array<{ title: string; panels: PanelDefinition[] }> {
	const byType = new Map(panels.map((panel) => [panel.type, panel]));
	const groups: Array<{ title: string; panels: PanelDefinition[] }> = PANEL_GROUPS.map((group) => ({
		title: group.title,
		panels: group.types.flatMap((type) => {
			const panel = byType.get(type);
			if (!panel) return [];
			byType.delete(type);
			return [panel];
		}),
	}));

	const ungrouped = [...byType.values()].sort((left, right) => left.title.localeCompare(right.title));
	if (ungrouped.length > 0) groups.push({title: 'Other', panels: ungrouped});
	return groups.filter((group) => group.panels.length > 0);
}

export function LayoutToolbar({onSignOut}: { onSignOut: () => void }) {
	const [version, setVersion] = useState<string | null>(null);
	const [panelQuery, setPanelQuery] = useState('');
	const panelMenu = useRef<HTMLDetailsElement>(null);
	const panelSearch = useRef<HTMLInputElement>(null);

	const name = useLayoutStore((s) => s.doc.name);
	const savedLayouts = useLayoutStore((s) => s.savedLayouts);
	const activeId = useLayoutStore((s) => s.doc.id);
	const placedPanels = useLayoutStore((s) => s.doc.panels);
	const store = useLayoutStore.getState();

	useEffect(() => {
		const controller = new AbortController();
		void api.version(controller.signal)
		.then((info) => setVersion(info.idhan_server_version.string))
		.catch(() => {
		});
		return () => controller.abort();
	}, []);

	const panels = useMemo(() => listPanels(), []);
	const openPanelTypes = useMemo(() => new Set(Object.values(placedPanels).map((panel) => panel.type)), [placedPanels]);
	const panelGroups = useMemo(() => {
		const query = panelQuery.trim().toLocaleLowerCase();
		const filtered = query
			? panels.filter((panel) =>
				[panel.title, panel.description ?? '', panel.type].some((value) =>
					value.toLocaleLowerCase().includes(query)))
			: panels;
		return groupPanels(filtered);
	}, [panelQuery, panels]);

	function onAddPanel(type: string) {
		store.addPanel(type);
		setPanelQuery('');
		if (panelMenu.current) panelMenu.current.open = false;
	}

	function onPanelMenuToggle(event: SyntheticEvent<HTMLDetailsElement>) {
		if (event.currentTarget.open) window.requestAnimationFrame(() => panelSearch.current?.focus());
		else setPanelQuery('');
	}

	function onNewLayout() {
		const chosen = window.prompt('Name for the new layout:', 'Untitled');
		if (chosen) store.newLayout(chosen.trim() || 'Untitled');
	}

	function onExport() {
		const doc = useLayoutStore.getState().doc;
		const blob = new Blob([JSON.stringify(doc, null, 2)], {type: 'application/json'});
		const url = URL.createObjectURL(blob);
		const anchor = document.createElement('a');
		anchor.href = url;
		anchor.download = `${doc.name || 'layout'}.idhan-layout.json`;
		anchor.click();
		URL.revokeObjectURL(url);
	}

	function onImport(event: ChangeEvent<HTMLInputElement>) {
		const file = event.target.files?.[0];
		event.target.value = '';
		if (!file) return;

		file.text()
		.then((text) => {
			let parsed: unknown;
			try {
				parsed = JSON.parse(text);
			} catch {
				window.alert('That file is not valid JSON.');
				return;
			}
			if (!store.importLayout(parsed)) window.alert('That file is not a readable IDHAN layout.');
		})
		.catch(() => window.alert('Could not read the file.'));
	}

	return (
		<header className="toolbar">
			<h1 className="toolbar-brand">IDHAN</h1>
			{version && <span className="toolbar-version">v{version}</span>}

			<details className="toolbar-menu" ref={panelMenu} onToggle={onPanelMenuToggle}>
				<summary className="toolbar-button">Add panel</summary>
				<div className="toolbar-dropdown panel-picker">
					<input
						ref={panelSearch}
						className="panel-picker-search"
						type="search"
						value={panelQuery}
						onChange={(event) => setPanelQuery(event.target.value)}
						placeholder="Search panels"
						aria-label="Search panels"
					/>
					{panelGroups.map((group) => (
						<section className="panel-picker-group" key={group.title}>
							<h2 className="list-heading">{group.title}</h2>
							{group.panels.map((panel) => (
								<button
									type="button"
									className="dropdown-item"
									title={panel.description}
									key={panel.type}
									onClick={() => onAddPanel(panel.type)}
								>
									{panel.title}
									{panel.singleton && openPanelTypes.has(panel.type) &&
                                        <span className="metadata"> (open)</span>}
								</button>
							))}
						</section>
					))}
					{panelGroups.length === 0 && <p className="empty">No panels match.</p>}
				</div>
			</details>

			<details className="toolbar-menu">
				<summary className="toolbar-button">Layouts</summary>
				<div className="toolbar-dropdown">
					<input
						className="toolbar-name"
						value={name}
						onChange={(event) => store.renameLayout(event.target.value)}
						aria-label="Layout name"
					/>
					<button type="button" className="dropdown-item" onClick={() => store.saveNamedLayout()}>
						Save “{name}”
					</button>
					<button type="button" className="dropdown-item" onClick={onNewLayout}>New layout…</button>
					<button type="button" className="dropdown-item" onClick={onExport}>Export to file…</button>
					<label className="dropdown-item">
						Import from file…
						<input type="file" accept="application/json,.json" onChange={onImport} hidden/>
					</label>
					{savedLayouts.length > 0 && <div className="dropdown-divider"/>}
					{savedLayouts.map((layout) => (
						<div key={layout.id} className={`dropdown-row${layout.id === activeId ? ' is-active' : ''}`}>
							<button type="button" className="dropdown-item grow"
									onClick={() => store.loadNamedLayout(layout.id)}>
								{layout.name}
							</button>
							<button
								type="button"
								className="dropdown-item"
								aria-label={`Delete ${layout.name}`}
								onClick={() => store.deleteNamedLayout(layout.id)}
							>
								Delete
							</button>
						</div>
					))}
				</div>
			</details>

			<button type="button" className="toolbar-button toolbar-end" onClick={onSignOut}>Sign out</button>
		</header>
	);
}
