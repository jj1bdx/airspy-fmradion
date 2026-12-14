// airspy-fmradion
// Software decoder for FM broadcast radio with Airspy
//
// Copyright (C) 2015 Edouard Griffiths, F4EXB
// Copyright (C) 2019-2026 Kenji Rikitake, JJ1BDX
//
// This program is free software: you can redistribute it and/or modify
// it under the terms of the GNU General Public License as published by
// the Free Software Foundation, either version 3 of the License, or
// (at your option) any later version.
//
// This program is distributed in the hope that it will be useful,
// but WITHOUT ANY WARRANTY; without even the implied warranty of
// MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
// GNU General Public License for more details.
//
// You should have received a copy of the GNU General Public License
// along with this program.  If not, see <https://www.gnu.org/licenses/>.

#include <algorithm>

#include "FineTuner.h"

// class FineTuner

// Constructors.
FineTuner::FineTuner(unsigned const int table_size, const int freq_shift)
    : m_index(0), m_table_size(table_size), m_table(table_size),
      m_phase_table(table_size) {
  set_freq_shift(freq_shift);
}

// Set shift frequency table while maintaining the phase continuity.
void FineTuner::set_freq_shift(const int freq_shift) {
  // Get the current phase value and set it as the offset, wrapped into 0 <=
  // offset <= 2*M_PI. Right after construction m_index == 0 and
  // m_phase_table[0] == 0, so the offset is zero.
  double phase_offset = std::fmod(m_phase_table[m_index], 2.0 * M_PI);
  m_index = 0;
  // Initialize the sin/cos and phase values.
  double phase_step = 2.0 * M_PI / double(m_table_size);
  for (unsigned int i = 0; i < m_table_size; i++) {
    double phi = ((((int64_t)freq_shift * i) % m_table_size) * phase_step) +
                 phase_offset;
    double pcos = cos(phi);
    double psin = sin(phi);
    m_table[i] = IQSample(static_cast<float>(pcos), static_cast<float>(psin));
    m_phase_table[i] = phi;
  }
}

// Process samples.
// Multiplies the input by the table, one contiguous table segment per VOLK
// call: from m_index to the table end, then from the table start.
void FineTuner::process(const IQSampleVector &samples_in,
                        IQSampleVector &samples_out) {
  unsigned int tblidx = m_index;
  const unsigned int tblsiz = m_table.size();
  const unsigned int n = samples_in.size();

  samples_out.resize(n);

  unsigned int done = 0;
  while (done < n) {
    const unsigned int chunk = std::min(n - done, tblsiz - tblidx);
    volk_32fc_x2_multiply_32fc(samples_out.data() + done,
                               samples_in.data() + done,
                               m_table.data() + tblidx, chunk);
    done += chunk;
    tblidx += chunk;
    if (tblidx == tblsiz) {
      tblidx = 0;
    }
  }

  m_index = tblidx;
}

// end
