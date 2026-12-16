import type { StorageBackend, StorageFileHint, StorageWriter } from './index.js';
export declare const getOPFSPath: (blob: Blob) => string[] | undefined;
export declare class OPFSBackend implements StorageBackend {
    isSupported(): boolean;
    read(key: string): Promise<Blob | null>;
    write(key: string, stream: ReadableStream, _hint?: StorageFileHint, offset?: number): Promise<void>;
    canWriteAt(): boolean;
    openWriter(key: string, offset: number): Promise<StorageWriter>;
    getSize(key: string): Promise<number>;
    list(): Promise<Array<{
        key: string;
        size: number;
    }>>;
    delete(key: string): Promise<void>;
}
