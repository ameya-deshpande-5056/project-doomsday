export declare const GGUF_SPLIT_CONFIG: {
    maxFileSize: number;
    shardSize: number;
};
export declare const readGgufInfo: (blob: Blob) => Promise<{
    arch: string;
    type: string;
    splitCount: number;
    tensorNames: string[];
}>;
/**
 * Split a GGUF file of `GGUF_SPLIT_CONFIG.maxFileSize` or more into virtual shards named `<name>-0000k-of-0000n.gguf`.
 * Smaller files and files that are already a split are returned as they are.
 */
export declare const splitBigGguf: (blob: Blob) => Promise<Blob[]>;
