# HD blood
Based on run 46648446026 (aa1c42d4). Stable style IDs, RGBA8 texture array (70 layers), 256/512/1024/2048, default 1024. Startup CPU preparation and incremental GPU compilation, actor material variant prewarm. No guarantee that the queue finishes before first hit. Texture array requires GL_EXT_texture_array with GLSL 120. No BC3 GPU compression or legacy GPU fallback in this iteration. Restart for resolution; reload for existing pigment. Existing save format unchanged.

Brightness applies to all blood pigments, preserving their relative RGB ratios. Magic marks bypass brightness scaling.

Compatibility hotfix: restore sampler2D and conventional 8x9 atlas, retaining preload and pigment settings. Atlas tiles capped at 1024 for dimensions; 2048 selection currently maps to 1024.
