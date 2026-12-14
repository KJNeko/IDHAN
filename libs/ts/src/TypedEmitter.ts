export type Listener<T> = (value: T) => void;

export class TypedEmitter<T extends Record<string, any>> {
	private listeners: { [K in keyof T]?: Set<Listener<T[K]>> } = {};

	on<K extends keyof T>(event: K, callback: Listener<T[K]>): () => void {
		const listeners = this.listeners[event] ?? new Set<Listener<T[K]>>();
		this.listeners[event] = listeners;

		listeners.add(callback);
		return () => {
			listeners.delete(callback);
		};
	}

	emit<K extends keyof T>(event: K, value: T[K]) {
		for (const listener of this.listeners[event] ?? [])
			listener(value);
	}
}
