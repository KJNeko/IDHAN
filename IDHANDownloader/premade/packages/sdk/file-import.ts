import type {ImportableFile, ImportWritable} from "./session.js";

type WritableFile = ImportableFile & { readonly writable: ImportWritable };

declare const idhan: {
	createFile(): Promise<WritableFile>;
	createFile(body: Blob): Promise<ImportableFile>;
};

export function createFile(): Promise<WritableFile>;
export function createFile(body: Blob): Promise<ImportableFile>;
export function createFile(body?: Blob): Promise<ImportableFile> {
	return body === undefined ? idhan.createFile() : idhan.createFile(body);
}
