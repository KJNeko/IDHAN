/**
 * Credential lifecycle for the WebUI. The server decides what it accepts: with API auth disabled it
 * approves every request, including ones without a key, so the client never validates the key itself.
 */

import {ApiError, api, setKey} from '../api/client';

const STORAGE_KEY = 'idhan.api_key';

export interface AuthedSession {
	/** Null when the server accepted requests without a key. */
	key: string | null;
}

function persist(key: string | null): void {
	setKey(key);
	try {
		if (key) localStorage.setItem(STORAGE_KEY, key);
		else localStorage.removeItem(STORAGE_KEY);
	} catch {
		// Private-mode / disabled storage: the in-memory key still works for this tab.
	}
}

function clear(): void {
	persist(null);
}

function storedKey(): string | null {
	try {
		return localStorage.getItem(STORAGE_KEY);
	} catch {
		return null;
	}
}

function isRejection(error: unknown): boolean {
	return error instanceof ApiError && (error.status === 400 || error.status === 401 || error.status === 403);
}

export class InvalidKeyError extends Error {
	constructor() {
		super('That key was not accepted by the server.');
		this.name = 'InvalidKeyError';
	}
}

/**
 * Log in with whatever the user entered; an empty entry tries without a key. Throws InvalidKeyError if
 * the server rejects it, or an ApiError for transport/other failures.
 */
export async function login(input: string): Promise<AuthedSession> {
	const key = input.trim() || null;

	try {
		await api.auth.verifyKey(key);
	} catch (error) {
		clear();
		if (isRejection(error)) throw new InvalidKeyError();
		throw error;
	}

	persist(key);
	return {key};
}

/**
 * Restore a session on boot: the stored key if the server still accepts it, otherwise no key if the
 * server accepts that. Returns null when the user has to log in.
 */
export async function restore(): Promise<AuthedSession | null> {
	const candidates = [...new Set([storedKey(), null])];

	for (const key of candidates) {
		try {
			await api.auth.verifyKey(key);
			persist(key);
			return {key};
		} catch (error) {
			if (!isRejection(error)) return null;
		}
	}

	clear();
	return null;
}

export async function logout(): Promise<void> {
	clear();
}
