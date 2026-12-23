import {Fragment, useEffect, useLayoutEffect, useRef, useState, type MouseEvent, type ReactNode} from 'react';
import type {RelationshipOwner} from '@idhan/client';
import {TagRelationshipEdit, TagRelationshipList, type RelationshipKind} from './Relationships';
import {Status, useArchive, useLoad} from './ui';

type Target = { id?: number; text: string; x: number; y: number };
type Scope = 'Sets' | 'Domains';
type Destination = { owner: RelationshipOwner; name: string };
type Action = 'Add' | 'Remove';

type Edit = Destination & { action: Action; kind: RelationshipKind };

export function useTagMenu(refresh: () => void) {
	const [target, setTarget] = useState<Target>();
	const [edit, setEdit] = useState<Edit>();

	function close() {
		setEdit(undefined);
		setTarget(undefined);
	}

	function onContextMenu(event: MouseEvent) {
		if (edit || !(event.target instanceof Element) || event.target.closest('.tag-menu')) return;
		const source = event.target.closest<HTMLElement>('[data-tag]')?.dataset;
		const text = source?.tag;
		if (!text) return;
		event.preventDefault();
		setTarget({id: source.tagId ? Number(source.tagId) : undefined, text, x: event.clientX, y: event.clientY});
	}

	return {
		onContextMenu,
		menu: target && (edit ?
			<TagRelationshipEdit {...edit} text={target.text} tagId={target.id} close={close}
								 done={() => {
				                     close();
				                     refresh();
			                     }}/> :
			<TagMenu target={target} close={close} edit={setEdit}/>),
	};
}

type Item = { label: string; submenu: ReactNode } | { label: string; run: () => void };
type PanelProps = {
	items: Item[];
	status?: ReactNode;
};

function Destinations({scope, target, edit}: { scope: Scope; target: Target; edit: (value: Edit) => void }) {
	const {client, domains} = useArchive();
	const {data, error} = useLoad(scope, async signal => {
		if (scope === 'Domains') return domains.map(({tag_domain_id, domain_name}) =>
			({owner: {tag_domain_id}, name: domain_name}));
		const sets = await client.relationshipSets(undefined, signal);
		return sets.map(({set_id, name}) => ({owner: {set_id}, name}));
	});

	function actions(entry: Destination) {
		const items = (['Add', 'Remove'] as const).map(action => {
			const kinds = (['Alias', 'Parent', 'Sibling'] as const).map(kind => ({
				label: kind + '…', run: () => edit({...entry, action, kind}),
			}));
			return {label: action, submenu: <Panel items={kinds}/>};
		});
		return <Panel items={items} status={
										<TagRelationshipList text={target.text} tagId={target.id} owner={entry.owner}/>
									}/>;
	}

	const status = <Status error={error} loading={!data}
	                       empty={!data?.length && 'No ' + scope.toLowerCase() + ' available.'}/>;
	return <Panel status={status} items={(data ?? []).map(entry => ({label: entry.name, submenu: actions(entry)}))}/>;
}

function Panel({items, status, target}: PanelProps & { target?: Target }) {
	const panel = useRef<HTMLDivElement>(null);
	const [active, setActive] = useState<number>();
	const focusChild = useRef(false);
	const timer = useRef<number | undefined>(undefined);
	const current = active === undefined ? undefined : items[active];

	useLayoutEffect(() => {
		const popup = panel.current!;
		const parent = popup.parentElement!;
		const trigger = parent.querySelector<HTMLElement>(':scope > button[aria-expanded=true]');

		function position() {
			const bounds = parent.getBoundingClientRect();
			const anchor = trigger?.getBoundingClientRect();
			const width = window.innerWidth;
			let x: number;
			if (target) {
				// Leave space for all five levels on the side with more room.
				const levels = 5;
				const available = Math.max(target.x, width - target.x);
				const size = Math.min(190, Math.max(120, Math.floor(available / levels)), Math.floor(width / levels));
				const leftward = target.x > width / 2;
				popup.style.setProperty('--panel-width', size + 'px');
				popup.dataset.side = leftward ? 'left' : 'right';
				x = leftward ? Math.max(target.x, levels * size) - size : Math.min(target.x, width - levels * size);
			} else {
				popup.dataset.side = parent.dataset.side;
				x = parent.dataset.side === 'left' ? bounds.left - popup.offsetWidth : bounds.right;
			}
			const y = target?.y ?? (anchor?.top ?? bounds.top) - 4;
			popup.style.left = Math.max(0, Math.min(x, window.innerWidth - popup.offsetWidth)) + 'px';
			popup.style.top = Math.max(0, Math.min(y, window.innerHeight - popup.offsetHeight)) + 'px';
		}

		position();
		const observer = new ResizeObserver(position);
		observer.observe(popup);
		if (!target) observer.observe(parent);
		window.addEventListener('resize', position);
		parent.addEventListener('scroll', position);
		return () => {
			window.clearTimeout(timer.current);
			observer.disconnect();
			window.removeEventListener('resize', position);
			parent.removeEventListener('scroll', position);
		};
	}, [target]);

	function open(index: number, focus: boolean) {
		window.clearTimeout(timer.current);
		focusChild.current = focus;
		setActive(index);
		if (focus && active === index) focusSubmenu();
	}

	function focusSubmenu() {
		const first = panel.current?.querySelector<HTMLButtonElement>(':scope > .tag-menu > button');
		if (first && focusChild.current) {
			first.focus({preventScroll: true});
			focusChild.current = false;
		}
	}

	useLayoutEffect(() => {
		if (!focusChild.current) return;
		focusSubmenu();
		if (!focusChild.current) return;
		// A set list can arrive after the user pressed Right.
		const observer = new MutationObserver(() => {
			focusSubmenu();
			if (!focusChild.current) observer.disconnect();
		});
		observer.observe(panel.current!, {childList: true, subtree: true});
		return () => observer.disconnect();
	}, [active]);

	return <div ref={panel} className="tag-menu" role="group" aria-label={target ? 'Tag actions' : undefined}
				onKeyDown={event => {
					// Let the parent panel close this branch and restore focus.
					if (event.key === 'ArrowLeft' && !target && (event.target as HTMLElement).parentElement === panel.current) return;
					event.stopPropagation();
					if (event.key !== 'ArrowLeft' && (event.target as HTMLElement).closest('.tag-menu-links')) return;
					const buttons = [...panel.current!.querySelectorAll<HTMLButtonElement>(':scope > button')];
					const index = buttons.indexOf(event.target as HTMLButtonElement);
					if (event.key === 'ArrowRight' && buttons[index]?.hasAttribute('aria-expanded')) open(index, true);
					else if (event.key === 'ArrowLeft' && active !== undefined) {
						buttons[active]?.focus();
						setActive(undefined);
					} else if (event.key === 'ArrowDown' || event.key === 'ArrowUp') {
						const step = event.key === 'ArrowDown' ? 1 : -1;
						setActive(undefined);
						buttons[(index + step + buttons.length) % buttons.length]?.focus();
					} else return;
					event.preventDefault();
				}}>
		{target && <strong className="selected-tag" title={target.text}>{target.text}</strong>}
		{status}
		{items.map((item, index) => <button key={index}
											aria-expanded={'submenu' in item ? active === index : undefined}
											onPointerEnter={event => {
												if (event.pointerType !== 'mouse') return;
												window.clearTimeout(timer.current);
												timer.current = window.setTimeout(() => open(index, false), 120);
											}}
											onPointerLeave={() => window.clearTimeout(timer.current)}
											onClick={event => 'run' in item ? item.run() : open(index, event.detail === 0)}>
			{item.label}
		</button>)}
		{current && 'submenu' in current && <Fragment key={active}>{current.submenu}</Fragment>}
	</div>;
}

function TagMenu({target, close, edit}: { target: Target; close: () => void; edit: (value: Edit) => void }) {
	const menu = useRef<HTMLDivElement>(null);
	useLayoutEffect(() => {
		const popup = menu.current!;
		popup.showPopover();
		popup.querySelector('button')?.focus({preventScroll: true});
	}, []);

	useEffect(() => {
		// The release of the secondary button can arrive after contextmenu.
		function outside(event: PointerEvent) {
			if (!menu.current?.contains(event.target as Node)) close();
		}

		function escape(event: KeyboardEvent) {
			if (event.key !== 'Escape') return;
			event.preventDefault();
			event.stopPropagation();
			close();
		}

		document.addEventListener('pointerdown', outside, true);
		document.addEventListener('keydown', escape, true);
		return () => {
			document.removeEventListener('pointerdown', outside, true);
			document.removeEventListener('keydown', escape, true);
		};
	}, [close]);

	async function copyTag() {
		close();
		try {
			await navigator.clipboard.writeText(target.text);
		} catch {
			window.prompt('Clipboard unavailable. Copy this tag manually.', target.text);
		}
	}

	return <div ref={menu} popover="manual" className="tag-menu-root">
		<Panel target={target} items={[
			{label: 'Copy tag', run: copyTag},
			{
				label: 'Relationships', submenu: <Panel items={(['Sets', 'Domains'] as const).map(scope => ({
					label: scope, submenu: <Destinations scope={scope} target={target} edit={edit}/>,
				}))}/>
			},
		]}/>
	</div>;
}
