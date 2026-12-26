import {createContext, useContext, useMemo, useRef, useState, type ReactNode} from 'react';
import {tagOrder, tagParts} from './tags';

const storageKey = 'idhan.tagColors';
const defaults = new Map([
	['creator', '#ff9999'],
	['character', '#8ee6a5'],
	['artist', '#ff9999'],
	['copyright', '#c5a5ff'],
	['meta', '#ffd08b'],
	['rating', '#ffacd7'],
	['series', '#c5a5ff'],
	['source', '#79dce6'],
	['species', '#b8da85'],
	['studio', '#ffb38b'],
	['system', '#91c6fc'],
	['year', '#ffdc80'],
]);

function loadColors() {
	try {
		const saved = localStorage.getItem(storageKey);
		if (saved) {
			const entries = Object.entries<string>(JSON.parse(saved));
			if (entries.every(([, color]) => typeof color === 'string' && /^#[0-9a-f]{6}$/i.test(color)))
				return new Map(entries);
		}
	} catch {
		// Storage may be disabled or contain invalid preferences.
	}
	return defaults;
}

const Colors = createContext(defaults);
const Order = createContext(tagOrder(defaults));

export function useTagOrder() {
	return useContext(Order);
}

export function TagLabel({text}: { text: string }) {
	const colors = useContext(Colors);
	return <span style={{color: colors.get(tagParts(text).namespace.toLowerCase())}}>{text}</span>;
}

export function TagColors({children}: { children: ReactNode }) {
	const [colors, setColors] = useState(loadColors);
	const order = useMemo(() => tagOrder(colors), [colors]);
	const [name, setName] = useState('');
	const [temporary, setTemporary] = useState(false);
	const dialog = useRef<HTMLDialogElement>(null);
	const namespace = name.toLowerCase().trim().replace(/:$/, '').trimEnd();
	const canAdd = namespace !== '' && !namespace.includes(':') && !colors.has(namespace);

	function save(next: Map<string, string>) {
		setColors(next);
		try {
			localStorage.setItem(storageKey, JSON.stringify(Object.fromEntries(next)));
			setTemporary(false);
		} catch {
			setTemporary(true);
		}
	}

	return <Colors.Provider value={colors}>
		<Order.Provider value={order}>
			<OpenColors.Provider value={() => dialog.current?.showModal()}>{children}</OpenColors.Provider>
		</Order.Provider>
		<dialog ref={dialog} className="tag-colors" aria-labelledby="colors-title">
			<h2 id="colors-title">Tag colors</h2>
			{temporary ? <p role="alert">Storage unavailable. Changes last until reload.</p> :
				<p>Changes are saved in this browser for this site.</p>}
			<div className="color-list">
				{Array.from(colors, ([key, color]) => (
					<div key={key} className="row">
						<label style={{color}}>
							<input type="color" value={color}
								   onChange={e => save(new Map(colors).set(key, e.target.value))}/>
							{key}
						</label>
						<button aria-label={'Remove color for ' + key} onClick={() => {
							const next = new Map(colors);
							next.delete(key);
							save(next);
						}}>Remove
						</button>
					</div>
				))}
			</div>
			<form className="row" onSubmit={e => {
				e.preventDefault();
				if (!canAdd) return;
				save(new Map(colors).set(namespace, '#91c6fc'));
				setName('');
				requestAnimationFrame(() => dialog.current?.querySelector('.color-list .row:last-child input')?.scrollIntoView({block: 'nearest'}));
			}}>
				<input aria-label="Namespace" placeholder="Namespace" value={name}
				       onChange={e => setName(e.target.value)}/>
				<button disabled={!canAdd}>Add namespace</button>
			</form>
			<footer className="row">
				<button onClick={() => save(defaults)}>Restore defaults</button>
				<button className="primary" onClick={() => dialog.current?.close()}>Done</button>
			</footer>
		</dialog>
	</Colors.Provider>;
}

const OpenColors = createContext<() => void>(() => {
});

export function TagColorsButton() {
	return <button onClick={useContext(OpenColors)}>Tag colors</button>;
}
