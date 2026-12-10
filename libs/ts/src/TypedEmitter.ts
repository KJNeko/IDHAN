import {applyPartial, type DeepPartial} from './state.js';

export type Listener<T> = (value: T) => void;

interface PartialListener<T> {
	initial: Listener<T>;
	update: Listener<DeepPartial<T>>;
}

export class TypedEmitter<T extends Record<string, any>> {
	private listeners: { [K in keyof T]?: Set<PartialListener<T[K]>> } = {};

	onPartial<K extends keyof T>(event: K, initial: Listener<T[K]>, update: Listener<DeepPartial<T[K]>>): () => void {
		const listeners = this.listeners[event] ?? new Set<PartialListener<T[K]>>();
		this.listeners[event] = listeners;

		const listener = {initial, update};
		listeners.add(listener);
		return () => {
			listeners.delete(listener);
		};
	}

	on<K extends keyof T>(event: K, callback: Listener<T[K]>): () => void {
		let current: T[K] | undefined;

		return this.onPartial(
			event,
			(value) => {
				current = value;
				callback(value);
			},
			(changes) => {
				const merged = applyPartial(current, changes);
				current = merged;
				callback(merged);
			});
	}

	emit<K extends keyof T>(event: K, value: T[K]) {
		for (const listener of this.listeners[event] ?? [])
			listener.initial(value);
	}

	emitPartial<K extends keyof T>(event: K, changes: DeepPartial<T[K]>) {
		for (const listener of this.listeners[event] ?? [])
			listener.update(changes);
	}
}
