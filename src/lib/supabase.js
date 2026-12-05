import { createClient } from '@supabase/supabase-js';

export const SUPABASE_URL =
  import.meta.env.VITE_SUPABASE_URL || 'https://tynphyctvfcguncraczo.supabase.co';

export const SUPABASE_PUBLISHABLE_KEY =
  import.meta.env.VITE_SUPABASE_PUBLISHABLE_KEY ||
  'sb_publishable_qdaeIYLgE9FSbqyg27wuwQ_g1o51_dO';

export const DEVICE_ID = import.meta.env.VITE_DEVICE_ID || 'smartdesk-01';

export const supabase = createClient(SUPABASE_URL, SUPABASE_PUBLISHABLE_KEY, {
  global: {
    fetch: (url, options = {}) => fetch(url, {
      ...options,
      signal: options.signal || AbortSignal.timeout(10000),
    }),
  },
  realtime: {
    params: {
      eventsPerSecond: 10,
    },
  },
});
